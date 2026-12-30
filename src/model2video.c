/* Copyright (c) R. Belmont, Olivier Galibert, ElSemi, Angelo Salese, Matthew Daniels
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's model2_v.cpp and model2rd.ipp, and the triangle and polygon setup of its
 * poly.h (all BSD-3-Clause); see LICENSES/BSD-3-Clause-MAME.txt. */
// The original Model 2 board's picture, as MAME draws it.
//
// The i960 writes the geometrizer a list of commands in the buffer RAM: windows (a viewport and its
// centers), matrices, the light, texture parameters, and objects (strips of triangles and quads that
// share edges, in the polygon ROM or the two polygon RAMs the list fills). On the original board the
// geometrizer is a DSP with its program in ROM; this is MAME's simulation of it, which transforms, lights
// and hands each polygon on to the rasterizer as words, as the DSP does. The rasterizer culls and clips
// them, sorts them by their z (each window's over the earlier ones'), and draws them front to back,
// a pixel once, flat or textured (bilinear, mipmapped, with a microtexture), into a 496x384 picture
// between the tile layers' two drawings.
//
// MAME parses a field's list when the vertical blank begins (every other one at 30 frames a second)
// and draws it when the blank ends. The polygon count is the only thing the i960 reads back.
//
// With model1Mame285 (mdlrun -mame285, for comparing pictures with the MAME 0.285 tools run), it draws as
// 0.285 does instead: each clipped polygon cut into a fan of triangles (the count the i960 reads is
// theirs), and a texel's depth from x86's approximate reciprocal (rcpss, on x86 hosts only).
//
// Integer overflow wraps here, as on the x86 MAME runs on (the file is built with -fwrapv), and a float
// out of an int's range converts to INT32_MIN as x86 converts it. Where MAME would read past an array,
// the read wraps in it; where it stops (too many polygons, a command it doesn't know), this goes on and
// counts it.
#include "model2video.h"
#include "inline.h"
#include "model1.h"
#include "model1video.h"
#include "mdlthread.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#if defined(__x86_64__) || defined(__i386__)
#include <xmmintrin.h>
#endif

enum {
	WIDTH = 496,
	HEIGHT = 384,
	MAX_POLYGONS = 32768,
	NO_POLY = -1,
};

static inline uint16_t le16(const uint8_t* p) {
	return (uint16_t) (p[0] | p[1] << 8);
}

static inline uint32_t le32(const uint8_t* p) {
	return (uint32_t) p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}

static inline float u2f(uint32_t v) {
	float f;
	memcpy(&f, &v, sizeof(f));
	return f;
}

static inline uint32_t f2u(float f) {
	uint32_t v;
	memcpy(&v, &f, sizeof(v));
	return v;
}

// A float to an int as x86 converts it (cvttss2si): out of range, or NaN, gives INT32_MIN.
static inline int32_t toInt(float f) {
	return f >= -2147483648.0f && f < 2147483648.0f ? (int32_t) f : INT32_MIN;
}

static inline int32_t toIntD(double f) {
	return f >= -2147483648.0 && f < 2147483648.0 ? (int32_t) f : INT32_MIN;
}

// A vertex (MAME's poly_vertex): p is z, u and v.
struct Vtx {
	float x, y;
	float p[3];
};
#define PZ p[0]
#define PU p[1]
#define PV p[2]

struct Plane {
	struct Vtx normal;  // (its distance is always 0)
};

struct TexParam {
	float diffuse, ambient, specularScale;
	uint32_t specularControl;
};

struct Poly {
	struct Vtx v[8];
	int32_t next;
	uint8_t n;
	uint16_t z;
	uint16_t texheader[4];
	uint8_t luma;
	int32_t texlod;
	int16_t viewport[4];
	int16_t center[2];
	uint8_t window;
};

// The video's state, for save states: no pointers. The polygons a list makes are drawn in the same
// vertical blank, so they are not kept, except in dest's place where only a GPU has their picture
// (keepList).
static struct {
	// The geometrizer
	uint32_t mode;  // bit 0: specular, bit 1: normals computed
	float matrix[12];
	struct Vtx focus, light;
	float lod;
	float coef[32];
	struct TexParam texParam[32];
	uint32_t polyRam[2][0x8000];

	// The rasterizer
	int16_t viewport[4];
	int16_t center[4][2];
	uint16_t centerSel;
	uint32_t reverse;
	int32_t zAdjust;
	float polygonZ;
	uint8_t masterZclip;
	uint32_t curCommand;
	uint32_t cmd[32];
	uint32_t cmdIndex;
	uint32_t polyCount;
	uint16_t minZ, maxZ;
	uint16_t textureRam[0x10000];
	uint8_t logRam[0x8000];
	uint8_t curWindow;
	struct Plane clip[4][4];

	// The screen
	int16_t crtcX, crtcY;    // MAME's m_crtc_xoffset and m_crtc_yoffset
	int16_t rendX, rendY;    // its renderer's m_xoffs and m_yoffs (90 and -8 until the tile chip sets them)
	bool renderDone, paletteDirty;
	uint32_t pens[0x2000];
	uint32_t dest[WIDTH * HEIGHT];  // the polygons' picture: 0, or 0xff000000 and the color
} v;

static struct Poly polys[MAX_POLYGONS];
static int32_t sorted[0x10000];  // each z's polygons, the last added first
static uint8_t fill[WIDTH * HEIGHT];
static uint8_t gammaTable[256];
static const struct Model2VideoRam* R;  // the geometrizer's memory

// What the drawing takes of the board's state as it begins (model2VideoDrawBegin), so that the board can
// run on while it draws, and the memory it draws from (perhaps a copy). Not state.
static struct {
	uint32_t pens[0x2000];
	int16_t crtcX, crtcY, rendX, rendY;
} d;
static const struct Model2VideoRam* D;

// Whether ready[] still holds the polygons of the last picture drawn (v.renderDone), and whether they
// must be drawn again before that picture can be shown again: after a state's load, or another renderer's
// start. Not state.
static bool listKept, redraw;
struct Model2VideoCounts model2VideoCounts;

size_t model2VideoStateSize(void) {
	return sizeof(v);
}

void model2VideoPower(void) {
	memset(&v, 0, sizeof(v));
	listKept = redraw = false;
	v.rendX = 90;
	v.rendY = -8;
	for (int i = 0; i < 0x10000; i++) {
		sorted[i] = NO_POLY;
	}
	// MAME: "convert color space; this works OK for most games"
	for (int i = 0; i < 256; i++) {
		double const raw = (i - 64.0) * 255.0 / 191.0;
		gammaTable[i] = (uint8_t) (raw > 0.0 ? raw : 0.0);
	}
}

// ---- The board's writes

static inline uint16_t xlat(uint32_t i) {
	return le16(D->colorXlat + 2 * (i % 0x6000));
}

static uint32_t tilePen(const uint8_t* colorXlat, uint16_t c) {
	uint8_t r = (uint8_t) le16(colorXlat + 2 * (0x0080 / 2 + ((c >> 0) & 0x1f) * 0x100));
	uint8_t g = (uint8_t) le16(colorXlat + 2 * (0x4080 / 2 + ((c >> 5) & 0x1f) * 0x100));
	uint8_t b = (uint8_t) le16(colorXlat + 2 * (0x8080 / 2 + ((c >> 10) & 0x1f) * 0x100));
	return (uint32_t) gammaTable[r] << 16 | (uint32_t) gammaTable[g] << 8 | gammaTable[b];
}

void model2VideoPaletteWrite(const struct Model2VideoRam* ram, uint32_t index) {
	index &= 0x1fff;
	v.pens[index] = tilePen(ram->colorXlat, le16(ram->palette + 2 * index));
}

void model2VideoColorXlatWrite(uint32_t index) {
	if ((index & 0xff) == 0x80 / 2) {
		v.paletteDirty = true;  // the tile layers' color table (MAME never clears this)
	}
}

void model2VideoZclip(uint32_t data) {
	v.masterZclip = (uint8_t) data;  // 0xff turns z clipping off
}

void model2VideoHsync(uint16_t data) {
	v.crtcX = (int16_t) (84 + (int16_t) data);
	v.rendX = v.crtcX;
}

void model2VideoVsync(uint16_t data) {
	v.crtcY = (int16_t) (130 + (int16_t) data);
	v.rendY = v.crtcY;
}

uint32_t model2VideoPolygonCount(void) {
	return v.polyCount;
}

// ---- Math

static inline void transformPoint(struct Vtx* p, const float* m) {
	float const tx = (p->x * m[0]) + (p->y * m[3]) + (p->PZ * m[6]) + (m[9]);
	float const ty = (p->x * m[1]) + (p->y * m[4]) + (p->PZ * m[7]) + (m[10]);
	float const tz = (p->x * m[2]) + (p->y * m[5]) + (p->PZ * m[8]) + (m[11]);
	p->x = tx;
	p->y = ty;
	p->PZ = tz;
}

static inline void transformVector(struct Vtx* p, const float* m) {
	float const tx = (p->x * m[0]) + (p->y * m[3]) + (p->PZ * m[6]);
	float const ty = (p->x * m[1]) + (p->y * m[4]) + (p->PZ * m[7]);
	float const tz = (p->x * m[2]) + (p->y * m[5]) + (p->PZ * m[8]);
	p->x = tx;
	p->y = ty;
	p->PZ = tz;
}

static inline void normalizeVector(struct Vtx* p) {
	float const n = (float) sqrt((double) ((p->x * p->x) + (p->y * p->y) + (p->PZ * p->PZ)));
	if (n != 0.0f) {
		float const oon = 1.0f / n;
		p->x *= oon;
		p->y *= oon;
		p->PZ *= oon;
	}
}

static inline float dot(const struct Vtx* a, const struct Vtx* b) {
	return (a->x * b->x) + (a->y * b->y) + (a->PZ * b->PZ);
}

static inline void cross3(struct Vtx* d, const struct Vtx* v0, const struct Vtx* v1, const struct Vtx* v2) {
	float const p1x = v1->x - v0->x, p1y = v1->y - v0->y, p1z = v1->PZ - v0->PZ;
	float const p2x = v2->x - v0->x, p2y = v2->y - v0->y, p2z = v2->PZ - v0->PZ;
	d->x = (p1y * p2z) - (p1z * p2y);
	d->y = (p1z * p2x) - (p1x * p2z);
	d->PZ = (p1x * p2y) - (p1y * p2x);
}

// A 1.8.23 float to the z-sort's 4.12 (MAME's float_to_zval, Aaron Giles').
static uint16_t floatToZval(float f, int32_t zAdjust) {
	int32_t const fpint = (int32_t) f2u(f);
	int32_t exponent = ((fpint >> 23) & 0xff) - ((zAdjust >> 23) & 0xff);
	uint32_t mantissa = (uint32_t) fpint & 0x7fffff;
	mantissa += 0x400;
	if (mantissa > 0x7fffff) {
		exponent++;
		mantissa = (mantissa & 0x7fffff) >> 1;
	}
	mantissa >>= 11;
	if (fpint < 0) {
		return 0;
	}
	if (exponent < -12) {
		return 0;
	}
	if (exponent < 0) {
		return (uint16_t) ((mantissa | 0x1000) >> -exponent);
	}
	if (exponent < 15) {
		return (uint16_t) (((uint32_t) (exponent + 1) << 12) | mantissa);
	}
	return 0xffff;
}

static int clipPolygon(const struct Vtx* in, int n, struct Vtx* out, const struct Plane* plane) {
	int count = 0;
	const struct Vtx* cur = in;
	float curdot = dot(cur, &plane->normal);
	int curin = curdot >= 0.0f;
	for (int i = 0; i < n; i++) {
		int const next = (i + 1) % n;
		if (curin) {
			out[count++] = *cur;
		}
		float const nextdot = dot(&in[next], &plane->normal);
		int const nextin = nextdot >= 0.0f;
		if (curin != nextin && !isnan(curdot) && !isnan(nextdot)) {
			float const scale = (0.0f - curdot) / (nextdot - curdot);
			out[count].x = cur->x + ((in[next].x - cur->x) * scale);
			out[count].y = cur->y + ((in[next].y - cur->y) * scale);
			out[count].PZ = cur->PZ + ((in[next].PZ - cur->PZ) * scale);
			out[count].PU = cur->PU + ((in[next].PU - cur->PU) * scale);
			out[count].PV = cur->PV + ((in[next].PV - cur->PV) * scale);
			count++;
		}
		curdot = nextdot;
		curin = nextin;
		cur++;
	}
	return count;
}

// ---- The rasterizer's input (MAME's model2_3d_push and model2_3d_process_polygon)

static inline uint16_t texWord(uint32_t address) {
	if (address & 0x800000) {
		return v.textureRam[address & 0xffff];
	}
	uint32_t const words = R->texRom ? R->texRomSize / 2 : 0;
	if (!words) {
		return 0;
	}
	return le16(R->texRom + 2 * (size_t) (address & (words - 1)));
}

static bool cull(uint32_t attr, float minZ, float maxZ) {
	if (((attr >> 17) & 1) == 0 && (v.cmd[9] & 0x00800000)) {
		return true;  // the back of a one-sided polygon
	}
	if (((attr >> 8) & 3) == 0) {
		return true;
	}
	if (v.masterZclip != 0xff && toIntD(1.0 / minZ) > v.masterZclip) {
		return true;
	}
	return maxZ < 0;
}

static void processPolygon(int nv, uint32_t attr) {
	struct Vtx o[4];
	memset(o, 0, sizeof(o));
	o[1].x = u2f(v.cmd[2] << 8);
	o[1].y = u2f(v.cmd[3] << 8);
	o[1].PZ = u2f(v.cmd[4] << 8);
	o[0].x = u2f(v.cmd[5] << 8);
	o[0].y = u2f(v.cmd[6] << 8);
	o[0].PZ = u2f(v.cmd[7] << 8);
	o[2].x = u2f(v.cmd[11] << 8);
	o[2].y = u2f(v.cmd[12] << 8);
	o[2].PZ = u2f(v.cmd[13] << 8);
	if (nv == 4) {
		o[3].x = u2f(v.cmd[14] << 8);
		o[3].y = u2f(v.cmd[15] << 8);
		o[3].PZ = u2f(v.cmd[16] << 8);
	} else {
		// for a triangle, P1(n) is P0(n), for the next one's link
		v.cmd[14] = v.cmd[11];
		v.cmd[15] = v.cmd[12];
		v.cmd[16] = v.cmd[13];
	}
	float minZ = o[0].PZ, maxZ = o[0].PZ;
	for (int i = 1; i < nv; i++) {
		if (o[i].PZ < minZ) {
			minZ = o[i].PZ;
		}
	}
	for (int i = 1; i < nv; i++) {
		if (o[i].PZ > maxZ) {
			maxZ = o[i].PZ;
		}
	}

	// The texture's points and header
	uint32_t tp = v.cmd[0];
	for (int i = 0; i < nv; i++) {
		o[i].PV = texWord(tp++);
		o[i].PU = texWord(tp++);
	}
	v.cmd[0] += (uint32_t) nv * 2;
	uint16_t header[4];
	for (int i = 0; i < 4; i++) {
		header[i] = texWord(v.cmd[1] + (uint32_t) i);
	}
	int32_t tho = (attr >> 12) & 0x1f;
	if (tho & 0x10) {
		tho |= -16;
	}
	v.cmd[1] += (uint32_t) (tho * 4);
	uint8_t const luma = (uint8_t) ((v.cmd[9] >> 15) & 0xff);
	int32_t const texlod = (int32_t) ((v.cmd[10] >> 8) & 0x7f80) - 0x3f80 + v.logRam[v.cmd[10] & 0x7fff];

	bool const culled = cull(attr, minZ, maxZ);
	float zvalue;
	switch ((attr >> 10) & 3) {
	case 0:
		zvalue = v.polygonZ;
		break;
	case 1:
		zvalue = minZ;
		break;
	case 2:
		zvalue = maxZ;
		break;
	default:
		zvalue = 1e10f;
		break;
	}
	v.polygonZ = zvalue;

	if (!culled) {
		struct Vtx in[64], out[64];  // (clipping a polygon that isn't convex can add a point an edge)
		memset(out, 0, sizeof(out));
		for (int i = 0; i < nv; i++) {
			in[i] = o[i];
		}
		int n = nv;
		for (int i = 0; i < 4; i++) {
			n = clipPolygon(in, n, out, &v.clip[v.centerSel][i]);
			for (int j = 0; j < n; j++) {
				in[j] = out[j];
			}
		}
		if (n > 2) {
			uint16_t const z = floatToZval(zvalue, v.zAdjust);
			if (n > 8) {
				n = 8;  // (MAME would write past its polygon's 8)
				model2VideoCounts.dropped++;
			}
			// MAME 0.289 keeps the polygon whole; 0.285 cut it into a fan of triangles.
			int const pieces = model1Mame285 ? n - 2 : 1;
			for (int t = 0; t < pieces; t++) {
				if (v.polyCount >= MAX_POLYGONS) {
					model2VideoCounts.dropped++;  // (MAME stops here: "Max polygon limit exceeded")
					break;
				}
				int32_t const k = (int32_t) v.polyCount++;
				struct Poly* p = &polys[k];
				p->z = z;
				memcpy(p->texheader, header, sizeof(header));
				p->luma = luma;
				p->texlod = texlod;
				memcpy(p->viewport, v.viewport, sizeof(p->viewport));
				p->center[0] = v.center[v.centerSel][0];
				p->center[1] = v.center[v.centerSel][1];
				p->window = v.curWindow;
				if (model1Mame285) {
					p->n = 3;
					p->v[0] = out[0];
					p->v[1] = out[t + 1];
					p->v[2] = out[t + 2];
				} else {
					p->n = (uint8_t) n;
					for (int i = 0; i < n; i++) {
						p->v[i] = out[i];
					}
				}
				p->next = sorted[z];
				sorted[z] = k;
				if (z < v.minZ) {
					v.minZ = z;
				}
				if (z > v.maxZ) {
					v.maxZ = z;
				}
			}
		}
	}

	switch ((attr >> 8) & 3) {
	case 0:
	case 2:
		for (int i = 0; i < 6; i++) {
			v.cmd[2 + i] = v.cmd[11 + i];
		}
		break;
	case 1:
		for (int i = 0; i < 3; i++) {
			v.cmd[5 + i] = v.cmd[11 + i];
		}
		break;
	case 3:
		for (int i = 0; i < 3; i++) {
			v.cmd[2 + i] = v.cmd[14 + i];
		}
		break;
	}
}

static int16_t sign12(uint32_t x) {
	x &= 0xfff;
	return (int16_t) (x & 0x800 ? -(int32_t) (0x800 - (x & 0x7ff)) : (int32_t) x);
}

static void push(uint32_t input) {
	if (v.curCommand == 0) {
		v.curCommand = input & 0x0f;
		v.cmdIndex = 0;
		if (v.curCommand == 1) {
			v.reverse = (input >> 4) & 1;
			v.centerSel = (input >> 6) & 3;
		}
		return;
	}
	v.cmd[v.cmdIndex++ & 31] = input;
	switch (v.curCommand) {
	case 0x01: {  // polygons
		if (v.cmdIndex < 9) {
			return;
		}
		uint32_t const attr = v.cmd[8];
		if ((attr & 3) == 0) {
			v.curCommand = 0;
			return;
		}
		if (attr & 1) {
			if (v.cmdIndex < 17) {
				return;
			}
			processPolygon(4, attr);
		} else {
			if (v.cmdIndex < 14) {
				return;
			}
			processPolygon(3, attr);
		}
		v.cmdIndex = 8;
		break;
	}
	case 0x03:  // a window
		if (v.cmdIndex < 6) {
			return;
		}
		v.viewport[0] = sign12(v.cmd[0] >> 12);
		v.viewport[1] = sign12(v.cmd[0]);
		v.viewport[2] = sign12(v.cmd[1] >> 12);
		v.viewport[3] = sign12(v.cmd[1]);
		for (int i = 0; i < 4; i++) {
			v.center[i][0] = sign12(v.cmd[2 + i] >> 12);
			v.center[i][1] = sign12(v.cmd[2 + i]);
			float const left = (float) (v.center[i][0] - v.viewport[0]);
			float const right = (float) (v.viewport[2] - v.center[i][0]);
			float const top = (float) (v.viewport[3] - v.center[i][1]);
			float const bottom = (float) (v.center[i][1] - v.viewport[1]);
			struct Plane* c = v.clip[i];
			memset(c, 0, sizeof(v.clip[i]));
			c[0].normal.x = 1.0f / hypotf(1.0f, left);
			c[0].normal.PZ = left / hypotf(1.0f, left);
			c[1].normal.x = -1.0f / hypotf(-1.0f, right);
			c[1].normal.PZ = right / hypotf(-1.0f, right);
			c[2].normal.y = -1.0f / hypotf(-1.0f, top);
			c[2].normal.PZ = top / hypotf(-1.0f, top);
			c[3].normal.y = 1.0f / hypotf(1.0f, bottom);
			c[3].normal.PZ = bottom / hypotf(1.0f, bottom);
		}
		v.curCommand = 0;
		break;
	case 0x04:  // texture or log RAM
		if (v.cmdIndex < 2) {
			return;
		}
		if (v.cmd[1] > 0 && v.cmdIndex >= 3) {
			uint32_t const address = v.cmd[0];
			if (address & 0x800000) {
				v.textureRam[address & 0xffff] = (uint16_t) v.cmd[2];
			} else {
				v.logRam[address & 0x7fff] = (uint8_t) v.cmd[2];
			}
			v.cmd[0]++;
			v.cmd[1]--;
			v.cmdIndex--;
		}
		if (v.cmd[1] == 0) {
			v.curCommand = 0;
		}
		break;
	case 0x08:  // the z-sort's mode
		v.zAdjust = (int32_t) (v.cmd[0] << 8);
		v.curCommand = 0;
		break;
	default:
		model2VideoCounts.badCommands++;  // (MAME stops: "Unknown rasterizer command")
		v.curCommand = 0;
		break;
	}
}

// ---- The geometrizer (MAME's geo_*)

enum { SRC_BUFFER, SRC_RAM0, SRC_RAM1, SRC_ROM };

struct Src {
	int kind;
	uint32_t i;
};

static uint32_t rd(struct Src* s) {
	uint32_t const i = s->i++;
	switch (s->kind) {
	case SRC_BUFFER:
		return le32(R->bufferRam + 4 * (i & 0x7fff));
	case SRC_RAM0:
		return v.polyRam[0][i & 0x7fff];
	case SRC_RAM1:
		return v.polyRam[1][i & 0x7fff];
	default: {
		uint32_t const words = R->polyRom ? R->polyRomSize / 4 : 0;
		return words ? le32(R->polyRom + 4 * (size_t) (i & (words - 1))) : 0;
	}
	}
}

static inline float rdf(struct Src* s) {
	return u2f(rd(s));
}

static void readPoint(struct Src* s, struct Vtx* p) {
	p->x = rdf(s);
	p->y = rdf(s);
	p->PZ = rdf(s);
}

static void pushPoint(const struct Vtx* p) {
	push(f2u(p->x) >> 8);
	push(f2u(p->y) >> 8);
	push(f2u(p->PZ) >> 8);
}

static void focus(struct Vtx* p) {
	p->x *= v.focus.x;
	p->y *= v.focus.y;
}

// An object's strip (MAME's geo_parse_np_ns, np_s, nn_ns and nn_s in one: normals present or computed
// from the points, specular or not). The usual layout gives each polygon 13 words: the
// attribute, a normal (skipped when normals are computed), a point and a
// second point (skipped for a triangle). Command 0x11, the object command
// with bit 4 set, reads a packed layout: no normal and no skipped words, so
// a triangle is an attribute and one point, a quad an attribute and two,
// and the normals are always computed from the points. (MAME reads 0x11
// like 0x01, which loses its place after the first polygon.)
static void parseObject(struct Src* in, uint32_t count, bool packed) {
	bool const computed = packed || (v.mode & 2), specularOn = v.mode & 1;
	struct Vtx point, normal, p0, p1, p2, p3;
	memset(&point, 0, sizeof(point));
	memset(&normal, 0, sizeof(normal));
	p2 = p3 = point;
	readPoint(in, &point);
	transformPoint(&point, v.matrix);
	p0 = point;
	focus(&point);
	pushPoint(&point);
	readPoint(in, &point);
	transformPoint(&point, v.matrix);
	p1 = point;
	focus(&point);
	pushPoint(&point);

	for (uint32_t i = 0; i < count; i++) {
		uint32_t const attr = rd(in);
		push(attr & 0x0003ffff);
		if (!computed) {
			readPoint(in, &normal);
			transformVector(&normal, v.matrix);
		}
		if ((attr & 3) == 0) {
			break;
		}
		if (computed && !packed) {
			in->i += 3;
		}
		readPoint(in, &point);
		transformPoint(&point, v.matrix);
		if (computed) {
			p2 = point;
			cross3(&normal, &p0, &p1, &p2);
			normalizeVector(&normal);
		}
		float const dotl = dot(&normal, &v.light);
		float const dotp = dot(&normal, &point);
		focus(&point);
		float const face = dotp >= 0 ? 0.0f : 256.0f;
		const struct TexParam* tp = &v.texParam[(attr >> 18) & 0x1f];
		float luminance = (dotl * dotp) < 0 ? 0.0f : fabsf(dotl);
		if (specularOn) {
			float specular = ((2 * dotl) * normal.PZ) - v.light.PZ;
			if (specular < 0) {
				specular = 0;
			}
			if (tp->specularControl == 0) {
				specular = 0;
			}
			if ((tp->specularControl >> 1) != 0) {
				specular *= specular;
			}
			if ((tp->specularControl >> 2) != 0) {
				specular *= specular;
			}
			if (((tp->specularControl + 1) >> 3) != 0) {
				specular *= specular;
			}
			specular *= tp->specularScale;
			luminance = (luminance * tp->diffuse) + tp->ambient + specular;
		} else {
			luminance = (luminance * tp->diffuse) + tp->ambient;
		}
		// std::clamp(luminance, 0, 255): a NaN stays one
		luminance = luminance < 0.0f ? 0.0f : 255.0f < luminance ? 255.0f : luminance;
		int32_t luma = toInt(luminance);
		luma = toInt((float) luma + face);
		float const coef = v.coef[attr >> 27];
		// (MAME's fabs here is C's, on a double; a float's gives the same pictures in the sets tried)
		float const distance = (float) ((double) coef * fabs((double) dotp) * (double) v.lod);
		push((uint32_t) luma << 15);
		push(f2u(distance) >> 8);
		pushPoint(&point);
		if (attr & 1) {
			readPoint(in, &point);
			transformPoint(&point, v.matrix);
			p3 = point;
			focus(&point);
			pushPoint(&point);
		} else {
			if (!packed) {
				in->i += 3;
			}
			p3 = p2;
		}
		if (computed) {
			switch ((attr >> 8) & 3) {
			case 0:
			case 2:
				p0 = p2;
				p1 = p3;
				break;
			case 1:
				p1 = p2;
				break;
			case 3:
				p0 = p3;
				break;
			}
		}
	}
	push(0);
}

static void geoObjectData(uint32_t opcode, struct Src* in) {
	uint32_t const tpa = rd(in), tha = rd(in), oba = rd(in);
	uint32_t obc = rd(in);
	push(opcode >> 23);
	push(tpa);
	push(tha);
	struct Src obj;
	if (oba & 0x01000000) {
		obj = (struct Src) {SRC_RAM1, oba & 0x7fff};
	} else if (oba & 0x00800000) {
		uint32_t const words = R->polyRom ? R->polyRomSize / 4 : 0;
		obj = (struct Src) {SRC_ROM, words ? oba & (words - 1) : 0};
	} else {
		obj = (struct Src) {SRC_RAM0, oba & 0x7fff};
	}
	if (obc == 0) {
		obc = 0xfffff;  // a count of 0 is the most
	}
	parseObject(&obj, obc, (opcode >> 23) & 0x10);
}

static void geoDirectData(uint32_t opcode, struct Src* in) {
	uint32_t const tpa = rd(in), tha = rd(in);
	push((opcode >> 23) - 1);
	push(tpa);
	push(tha);
	for (int i = 0; i < 6; i++) {
		push(rd(in) >> 8);
	}
	uint32_t attr;
	while (((attr = rd(in)) & 3) != 0) {
		push(attr & 0x00ffffff);
		for (int i = 0; i < ((attr & 1) ? 8 : 5); i++) {
			push(rd(in) >> 8);
		}
	}
	push(0);
}

static void geoWindowData(uint32_t opcode, struct Src* in) {
	push(opcode >> 23);
	v.curWindow++;
	for (int i = 0; i < 6; i++) {
		uint32_t y = rd(in);
		uint32_t const x = (y & 0x0fff0000) >> 4;
		y &= 0xfff;
		push(x | y);
	}
}

static void geoTextureData(uint32_t opcode, struct Src* in) {
	push(opcode >> 23);
	push(rd(in));
	uint32_t const count = rd(in);
	push(count);
	for (uint32_t i = 0; i < count; i++) {
		push(rd(in));
	}
}

static void geoPolygonData(struct Src* in) {
	uint32_t const address = rd(in);
	uint32_t* const ram = v.polyRam[address & 0x01000000 ? 1 : 0];
	uint32_t const count = rd(in);
	for (uint32_t i = 0; i < count; i++) {
		ram[(address + i) & 0x7fff] = rd(in);
	}
}

static void geoTextureParameters(struct Src* in) {
	uint32_t index = rd(in) >> 2;
	uint32_t const count = rd(in);
	for (uint32_t i = 0; i < count; i++) {
		uint32_t const param = rd(in);
		struct TexParam* tp = &v.texParam[index & 0x1f];
		tp->diffuse = (float) (param & 0xff);
		tp->ambient = (float) ((param >> 8) & 0xff);
		tp->specularControl = (param >> 24) & 0xff;
		tp->specularScale = (float) ((param >> 16) & 0xff);
		v.coef[index & 0x1f] = rdf(in);
		index = (index + 1) & 0x1f;
	}
}

static void geoLogData(uint32_t opcode, struct Src* in) {
	push(opcode >> 23);
	push(rd(in));
	uint32_t const count = rd(in);
	push(count << 2);
	for (uint32_t i = 0; i < count; i++) {
		uint32_t const data = rd(in);
		push(data & 0xff);
		push((data >> 8) & 0xff);
		push((data >> 16) & 0xff);
		push((data >> 24) & 0xff);
	}
}

// A command; false at the list's end.
static bool geoCommand(uint32_t opcode, struct Src* in) {
	switch ((opcode >> 23) & 0x1f) {
	case 0x00:
		push(opcode >> 23);
		break;
	case 0x01:
	case 0x11:
		geoObjectData(opcode, in);
		break;
	case 0x02:
	case 0x12:
		geoDirectData(opcode, in);
		break;
	case 0x03:
	case 0x13:
		geoWindowData(opcode, in);
		break;
	case 0x04:
		geoTextureData(opcode, in);
		break;
	case 0x05:
	case 0x15:
		geoPolygonData(in);
		break;
	case 0x06:
		geoTextureParameters(in);
		break;
	case 0x07:
	case 0x17:
		v.mode = rd(in);
		break;
	case 0x08:
	case 0x18:
		push(opcode >> 23);
		push(rd(in) >> 8);
		break;
	case 0x09:
	case 0x19:
		v.focus.x = rdf(in);
		v.focus.y = rdf(in);
		break;
	case 0x0a:
	case 0x1a:
		readPoint(in, &v.light);
		break;
	case 0x0b:
	case 0x1b:
		for (int i = 0; i < 12; i++) {
			v.matrix[i] = rdf(in);
		}
		break;
	case 0x0c:
	case 0x1c:
		for (int i = 0; i < 3; i++) {
			v.matrix[i + 9] = rdf(in);
		}
		break;
	case 0x0d:  // the DSP's RAM pushed on (MAME: unsupported, no set uses it)
		in->i += 2;
		break;
	case 0x0e: {  // the FIFO and polygon ROM test: only read through (MAME only logs it)
		in->i += 32;
		uint32_t const blocks = rd(in);
		in->i += 3 * blocks;
		break;
	}
	case 0x0f:
	case 0x1f:
		push(0xff000000);
		return false;
	case 0x10:
		in->i++;
		break;
	case 0x14:
		geoLogData(opcode, in);
		break;
	case 0x16:
		v.lod = rdf(in);
		break;
	case 0x1d: {  // code upload (MAME: unimplemented, no set uses it)
		in->i++;
		uint32_t const count = rd(in);
		in->i += 3 * count;
		break;
	}
	case 0x1e:  // code jump (likewise)
		in->i++;
		break;
	}
	return true;
}

void model2VideoGeoParse(const struct Model2VideoRam* ram, uint32_t readStart) {
	R = ram;
	// the rasterizer's frame begins (MAME's render_frame_start)
	if (v.polyCount > model2VideoCounts.polygonsMost) {
		model2VideoCounts.polygonsMost = v.polyCount;
	}
	v.polyCount = 0;
	for (int i = 0; i < 0x10000; i++) {
		sorted[i] = NO_POLY;
	}
	v.minZ = 0xffff;
	v.maxZ = 0;
	v.polygonZ = 1e10f;
	v.curWindow = 0;
	v.renderDone = false;
	listKept = redraw = false;

	struct Src in = {SRC_BUFFER, (readStart & 0x1ffff) / 4};
	uint32_t ops = 0;
	while (in.i < 0x20000 / 4 && ops++ < 0x8000) {
		uint32_t const opcode = rd(&in);
		if (opcode & 0x80000000) {
			in.i = (opcode & 0x1ffff) / 4;  // a jump
			continue;
		}
		if (!geoCommand(opcode, &in)) {
			break;
		}
	}
}

// ---- Drawing (MAME's model2rd.ipp)

struct Obj {
	uint32_t lumabase, colorbase;
	uint8_t checker;
	uint32_t sheet[2];  // which texture RAM: 0 or 1
	uint32_t texwidth, texheight, texx, texy;
	uint8_t texwrapx, texwrapy, texmirrorx, texmirrory, utex, utexminlod;
	uint32_t utexx, utexy;
	int32_t texlod;
	uint8_t luma;
};

static inline uint32_t sheetWord(uint32_t sheet, uint32_t i) {
	return le32(D->texture[sheet] + 4 * (size_t) (i & 0x7ffff));
}

static inline uint32_t lerp(uint32_t x, uint32_t y, uint32_t a) {
	return (x + (((y - x) * a) >> 8)) & 0x00ff00ff;
}

static inline uint32_t outColor(uint32_t cr, uint32_t cg, uint32_t cb, uint32_t luma) {
	uint32_t const r = gammaTable[xlat(cr + luma) & 0xff];
	uint32_t const g = gammaTable[xlat(cg + luma) & 0xff];
	uint32_t const b = gammaTable[xlat(cb + luma) & 0xff];
	return 0xff000000u | r << 16 | g << 8 | b;
}

static void drawSolid(int y, int startx, int stopx, const struct Obj* o, bool translucent) {
	if (translucent) {
		return;  // nothing to draw
	}
	uint32_t* const p = v.dest + y * WIDTH;
	uint8_t* const f = fill + y * WIDTH;
	uint32_t const luma = o->luma >> 2;
	uint32_t const color = le16(D->palette + 2 * ((o->colorbase + 0x1000) & 0x1fff));
	uint32_t const c = outColor(0x0000 / 2 + (((color >> 0) & 0x1f) << 8), 0x4000 / 2 + (((color >> 5) & 0x1f) << 8),
		0x8000 / 2 + (((color >> 10) & 0x1f) << 8), luma);
	int x = startx;
	int const dx = o->checker ? 2 : 1;
	if (o->checker && !((x ^ y) & 1)) {
		x++;
	}
	for (; x < stopx; x += dx) {
		if (f[x] == 0) {
			p[x] = c;
			f[x] = 0xff;
		}
	}
}

static uint32_t fetchBilinear(const struct Obj* o, int32_t level, int32_t u, int32_t vv, bool translucent) {
	uint32_t texW, texH, texX, texY, sheet;
	if (level == -1) {
		texW = texH = 128;
		texX = o->utexx;
		texY = o->utexy;
		sheet = o->sheet[1];
		u = (int32_t) ((uint32_t) u << (1 << o->utexminlod));
		vv = (int32_t) ((uint32_t) vv << (1 << o->utexminlod));
	} else {
		texW = o->texwidth >> level;
		texH = o->texheight >> level;
		texX = ((o->texx - 2048) >> level) & 2047;
		texY = ((o->texy - 1024) >> level) & 1023;
		sheet = o->sheet[level & 1];
		u >>= level;
		vv >>= level;
	}
	if (o->texmirrorx && (u & (int32_t) (texW << 8))) {
		u = ~u;
	}
	if (o->texmirrory && (vv & (int32_t) (texH << 8))) {
		vv = ~vv;
	}
	u -= 0x80;
	vv -= 0x80;
	uint32_t ufrac = (uint32_t) u & 0xff;
	uint32_t vfrac = (uint32_t) vv & 0xff;
	uint32_t u0 = (uint32_t) (u >> 8) & (texW - 1);
	uint32_t u1 = (u0 + 1) & (texW - 1);
	uint32_t v0 = (uint32_t) (vv >> 8) & (texH - 1);
	uint32_t v1 = (v0 + 1) & (texH - 1);
	if (!o->texwrapx && u1 == 0) {
		if (ufrac >= 0x80) {
			u0 = u1, u1++, ufrac = 0;
		} else {
			u1 = u0, u0--, ufrac = 0x100;
		}
	}
	if (!o->texwrapy && v1 == 0) {
		if (vfrac >= 0x80) {
			v0 = 0, v1++, vfrac = 0;
		} else {
			v1 = v0, v0--, vfrac = 0x100;
		}
	}
	// The four texels, from their two columns and two rows. The sheets are 2048x1024 but stored as
	// 1024x2048: a column past 1024 comes back by 1024 and flips the row's bit 10 (bit 18 of the address,
	// a row being a multiple of 512). Each 32-bit word holds a 2x2 block of 4-bit texels at each half.
	int const x0 = (int) (texX + u0), x1 = (int) (texX + u1);
	int const y0 = (int) (texY + v0), y1 = (int) (texY + v1);
	uint32_t const flip0 = x0 >= 1024 ? 0x40000u : 0, flip1 = x1 >= 1024 ? 0x40000u : 0;
	uint32_t const col0 = (uint32_t) ((x0 >= 1024 ? x0 - 1024 : x0) / 2), col1 = (uint32_t) ((x1 >= 1024 ? x1 - 1024 : x1) / 2);
	uint32_t const row0 = (uint32_t) ((y0 / 2) * 512), row1 = (uint32_t) ((y1 / 2) * 512);
	uint32_t const colShift0 = (col0 & 1) * 16 + (u0 & 1 ? 0 : 4), colShift1 = (col1 & 1) * 16 + (u1 & 1 ? 0 : 4);
	uint32_t const rowShift0 = v0 & 1 ? 0 : 8, rowShift1 = v1 & 1 ? 0 : 8;
	uint32_t t00 = (sheetWord(sheet, ((row0 ^ flip0) + col0) >> 1) >> (colShift0 + rowShift0) & 0x0f) << 4;
	uint32_t t01 = (sheetWord(sheet, ((row0 ^ flip1) + col1) >> 1) >> (colShift1 + rowShift0) & 0x0f) << 4;
	uint32_t t10 = (sheetWord(sheet, ((row1 ^ flip0) + col0) >> 1) >> (colShift0 + rowShift1) & 0x0f) << 4;
	uint32_t t11 = (sheetWord(sheet, ((row1 ^ flip1) + col1) >> 1) >> (colShift1 + rowShift1) & 0x0f) << 4;
	if (translucent) {
		if (t00 != 0xf0) {
			t00 |= 0x00800000;
		}
		if (t01 != 0xf0) {
			t01 |= 0x00800000;
		}
		if (t10 != 0xf0) {
			t10 |= 0x00800000;
		}
		if (t11 != 0xf0) {
			t11 |= 0x00800000;
		}
		if (t00 == 0xf0) {
			t00 = t01 & 0xff;
		}
		if (t01 == 0xf0) {
			t01 = t00 & 0xff;
		}
		if (t10 == 0xf0) {
			t10 = t11 & 0xff;
		}
		if (t11 == 0xf0) {
			t11 = t10 & 0xff;
		}
	}
	uint32_t t0x = lerp(t00, t01, ufrac);
	uint32_t t1x = lerp(t10, t11, ufrac);
	if (translucent) {
		if (t0x == 0xf0) {
			t0x = t1x & 0xff;
		}
		if (t1x == 0xf0) {
			t1x = t0x & 0xff;
		}
	}
	return lerp(t0x, t1x, vfrac);
}

static inline int32_t fastLog2(float value) {
	static const uint8_t table[128] = {
		0, 2, 5, 8, 11, 14, 16, 19, 22, 25, 27, 30, 33, 35, 38, 40,
		43, 46, 48, 51, 53, 56, 58, 61, 63, 65, 68, 70, 73, 75, 77, 80,
		82, 84, 87, 89, 91, 93, 96, 98, 100, 102, 104, 106, 109, 111, 113, 115,
		117, 119, 121, 123, 125, 127, 129, 132, 134, 136, 138, 140, 141, 143, 145, 147,
		149, 151, 153, 155, 157, 159, 161, 162, 164, 166, 168, 170, 172, 173, 175, 177,
		179, 181, 182, 184, 186, 188, 189, 191, 193, 194, 196, 198, 200, 201, 203, 205,
		206, 208, 209, 211, 213, 214, 216, 218, 219, 221, 222, 224, 225, 227, 229, 230,
		232, 233, 235, 236, 238, 239, 241, 242, 244, 245, 247, 248, 250, 251, 253, 254,
	};
	if (value < 0.0f) {
		return 0;
	}
	uint32_t const ival = f2u(value) >> 16;
	int32_t const exp = (int32_t) (ival >> 7) - 127;
	return (int32_t) ((uint32_t) exp << 8) | table[ival & 127];
}

// MAME 0.285's recip_approx: on x86, rcpss (its result is the processor's own: Intel's and AMD's differ).
static inline float recipApprox(float value) {
#if defined(__x86_64__) || defined(__i386__)
	return _mm_cvtss_f32(_mm_rcp_ss(_mm_set_ss(value)));
#else
	return 1.0f / value;
#endif
}

static inline int32_t clz32(uint32_t x) {
	return x ? __builtin_clz(x) : 32;
}

static void drawTex(int y, int startx, int stopx, float ooz, float uoz, float voz, float dooz, float duoz, float dvoz,
		const struct Obj* o, bool translucent) {
	uint32_t* const p = v.dest + y * WIDTH;
	uint8_t* const f = fill + y * WIDTH;
	uint32_t const minDim = o->texwidth < o->texheight ? o->texwidth : o->texheight;
	int32_t const maxLevel = 30 - clz32(minDim);
	uint32_t const colorbase = le16(D->palette + 2 * ((o->colorbase + 0x1000) & 0x1fff)) & 0x7fff;
	uint32_t const cr = 0x0000 / 2 + (((colorbase >> 0) & 0x1f) << 8);
	uint32_t const cg = 0x4000 / 2 + (((colorbase >> 5) & 0x1f) << 8);
	uint32_t const cb = 0x8000 / 2 + (((colorbase >> 10) & 0x1f) << 8);
	int x = startx;
	int dx = 1;
	if (o->checker) {
		if (!((x ^ y) & 1)) {
			x++;
			ooz += dooz;
			uoz += duoz;
			voz += dvoz;
		}
		dx = 2;
		dooz *= 2.0f;
		duoz *= 2.0f;
		dvoz *= 2.0f;
	}
	for (; x < stopx; x += dx, ooz += dooz, uoz += duoz, voz += dvoz) {
		if (f[x] > 0) {
			continue;
		}
		float const z = model1Mame285 ? recipApprox(ooz) : 1.0f / ooz;
		int32_t const mml = -o->texlod + fastLog2(z);
		int32_t level = mml >> 7;
		level = level < 0 ? 0 : level > maxLevel ? maxLevel : level;
		int32_t const u = toInt(uoz * z * 256.0f);
		int32_t const vv = toInt(voz * z * 256.0f);
		uint32_t t = fetchBilinear(o, level, u, vv, translucent);
		if (mml > 0 && level < maxLevel) {
			uint32_t const t2 = fetchBilinear(o, level + 1, u, vv, translucent);
			t = lerp(t, t2, (uint32_t) ((mml & 127) << 1));
		} else if (o->utex && mml < 0) {
			uint32_t const t2 = fetchBilinear(o, -1, u, vv, translucent);
			int32_t frac = -mml >> o->utexminlod;
			frac = frac < 127 ? frac : 127;
			t = lerp(t, t2, (uint32_t) frac);
		}
		if (translucent) {
			if (t < 0x00400000) {
				continue;
			}
			t &= 0xff;
		}
		uint8_t luma = (uint8_t) ((uint32_t) D->luma[(o->lumabase + (t >> 1)) & 0x7fff] * o->luma / 256);
		if (luma > 0x3f) {
			luma = 0x3f;
		}
		p[x] = outColor(cr, cg, cb, luma);
		f[x] = 0xff;
	}
}

// ---- Scan conversion (MAME's poly.h: render_triangle, render_polygon)

struct Rect {
	int minX, maxX, minY, maxY;
};

static int32_t roundCoordinate(float value) {
	if (value >= 2147483648.0f) {
		return INT32_MAX;
	}
	float const ipart = floorf(value);
	if (ipart < -2147483648.0f) {
		return INT32_MIN;
	}
	float const fpart = value - ipart;
	return toInt(ipart) + (fpart > 0.5f ? 1 : 0);
}

// A polygon ready to draw: projected, its viewport and texture worked out (render3d), so that each band
// of rows (drawBand) can draw it on its own.
struct Ready {
	struct Rect vp;
	struct Obj obj;
	int renderer;  // bit 1 textured, bit 0 translucent
	const struct Poly* poly;
};
static struct Ready ready[MAX_POLYGONS];
static int readyCount;

// The rows a band draws: from its first, every step-th. Each row of a polygon is worked out from its y
// alone, so the rows can be shared between threads with the same picture.
struct Rows {
	int first, step;
};

// The first row from y on that is the band's.
static inline int32_t bandStart(int32_t y, const struct Rows* rows) {
	int32_t const m = (y - rows->first) % rows->step;
	return m == 0 ? y : y + (m > 0 ? rows->step - m : -m);
}

static inline void span(const struct Ready* r, int y, int startx, int stopx, const float* start, const float* dpdx) {
	if (r->renderer & 2) {
		drawTex(y, startx, stopx, start[0], start[1], start[2], dpdx[0], dpdx[1], dpdx[2], &r->obj, r->renderer & 1);
	} else {
		drawSolid(y, startx, stopx, &r->obj, r->renderer & 1);
	}
}

static void renderTriangle(const struct Ready* r, const struct Rows* rows, const struct Vtx* a, const struct Vtx* b,
		const struct Vtx* c) {
	const struct Rect* const clip = &r->vp;
	const struct Vtx *v1 = a, *v2 = b, *v3 = c, *t;
	if (v2->y < v1->y) {
		t = v1, v1 = v2, v2 = t;
	}
	if (v3->y < v2->y) {
		t = v2, v2 = v3, v3 = t;
		if (v2->y < v1->y) {
			t = v1, v1 = v2, v2 = t;
		}
	}
	int32_t const v1y = roundCoordinate(v1->y), v3y = roundCoordinate(v3->y);
	int32_t const v1yclip = v1y > clip->minY ? v1y : clip->minY;
	int32_t const v3yclip = v3y < clip->maxY + 1 ? v3y : clip->maxY + 1;
	if (v3yclip - v1yclip <= 0) {
		return;
	}
	float const dxdy12 = (v2->y == v1->y) ? 0.0f : (v2->x - v1->x) / (v2->y - v1->y);
	float const dxdy13 = (v3->y == v1->y) ? 0.0f : (v3->x - v1->x) / (v3->y - v1->y);
	float const dxdy23 = (v3->y == v2->y) ? 0.0f : (v3->x - v2->x) / (v3->y - v2->y);

	float pstart[3], pdx[3], pdy[3];
	float const a00 = v2->y - v3->y, a01 = v3->x - v2->x, a02 = v2->x * v3->y - v3->x * v2->y;
	float const a10 = v3->y - v1->y, a11 = v1->x - v3->x, a12 = v3->x * v1->y - v1->x * v3->y;
	float const a20 = v1->y - v2->y, a21 = v2->x - v1->x, a22 = v1->x * v2->y - v2->x * v1->y;
	float const det = a02 + a12 + a22;
	if (fabsf(det) < 0.00001f) {
		for (int i = 0; i < 3; i++) {
			pdx[i] = pdy[i] = 0.0f;
			pstart[i] = v1->p[i];
		}
	} else {
		float const idet = 1.0f / det;
		for (int i = 0; i < 3; i++) {
			pdx[i] = idet * (v1->p[i] * a00 + v2->p[i] * a10 + v3->p[i] * a20);
			pdy[i] = idet * (v1->p[i] * a01 + v2->p[i] * a11 + v3->p[i] * a21);
			pstart[i] = idet * (v1->p[i] * a02 + v2->p[i] * a12 + v3->p[i] * a22);
		}
	}

	for (int32_t y = bandStart(v1yclip, rows); y < v3yclip; y += rows->step) {
		float const fully = (float) y + 0.5f;
		float const startx = v1->x + (fully - v1->y) * dxdy13;
		float const stopx = fully < v2->y ? v1->x + (fully - v1->y) * dxdy12 : v2->x + (fully - v2->y) * dxdy23;
		int32_t istartx = roundCoordinate(startx), istopx = roundCoordinate(stopx);
		if (istartx > istopx) {
			int32_t const s = istartx;
			istartx = istopx;
			istopx = s;
		}
		istartx = istartx > clip->minX ? istartx : clip->minX;
		istopx = istopx < clip->maxX + 1 ? istopx : clip->maxX + 1;
		if (istartx >= istopx) {
			istartx = istopx = 0;
		}
		float const fullstartx = (float) istartx + 0.5f;
		float start[3];
		for (int i = 0; i < 3; i++) {
			start[i] = pstart[i] + fullstartx * pdx[i] + fully * pdy[i];
		}
		span(r, y, istartx, istopx, start, pdx);
	}
}

struct Edge {
	const struct Vtx *v1, *v2;
	float dxdy;
	float dpdy[3];
};

static void renderPolygon(const struct Ready* r, const struct Rows* rows, const struct Vtx* vs, int n) {
	const struct Rect* const clip = &r->vp;
	float minx = vs[0].x, maxx = vs[0].x;
	int minv = 0, maxv = 0;
	for (int i = 1; i < n; i++) {
		if (vs[i].y < vs[minv].y) {
			minv = i;
		} else if (vs[i].y > vs[maxv].y) {
			maxv = i;
		}
		minx = vs[i].x < minx ? vs[i].x : minx;
		maxx = maxx < vs[i].x ? vs[i].x : maxx;
	}
	(void) minx;
	(void) maxx;
	int32_t const miny = roundCoordinate(vs[minv].y), maxy = roundCoordinate(vs[maxv].y);
	int32_t const minyclip = miny > clip->minY ? miny : clip->minY;
	int32_t const maxyclip = maxy < clip->maxY + 1 ? maxy : clip->maxY + 1;
	if (maxyclip - minyclip <= 0) {
		return;
	}
	struct Edge fedges[8], bedges[8];
	memset(fedges, 0, sizeof(fedges));
	memset(bedges, 0, sizeof(bedges));
	struct Edge* e = fedges;
	for (int cur = minv; cur != maxv; cur = cur == n - 1 ? 0 : cur + 1) {
		e->v1 = &vs[cur];
		e->v2 = &vs[cur == n - 1 ? 0 : cur + 1];
		if (e->v1->y == e->v2->y) {
			continue;
		}
		float const ooy = 1.0f / (e->v2->y - e->v1->y);
		e->dxdy = (e->v2->x - e->v1->x) * ooy;
		for (int i = 0; i < 3; i++) {
			e->dpdy[i] = (e->v2->p[i] - e->v1->p[i]) * ooy;
		}
		e++;
	}
	e = bedges;
	for (int cur = minv; cur != maxv; cur = cur == 0 ? n - 1 : cur - 1) {
		e->v1 = &vs[cur];
		e->v2 = &vs[cur == 0 ? n - 1 : cur - 1];
		if (e->v1->y == e->v2->y) {
			continue;
		}
		float const ooy = 1.0f / (e->v2->y - e->v1->y);
		e->dxdy = (e->v2->x - e->v1->x) * ooy;
		for (int i = 0; i < 3; i++) {
			e->dpdy[i] = (e->v2->p[i] - e->v1->p[i]) * ooy;
		}
		e++;
	}
	if (!fedges[0].v1 || !bedges[0].v1) {
		return;  // (no edge that isn't flat: MAME would read past its list)
	}
	const struct Edge *ledge, *redge;
	if ((fedges[0].v1 == bedges[0].v1 && fedges[0].dxdy < bedges[0].dxdy) ||
			(fedges[0].v1 != bedges[0].v1 && fedges[0].v1->x < bedges[0].v1->x)) {
		ledge = fedges;
		redge = bedges;
	} else {
		ledge = bedges;
		redge = fedges;
	}
	for (int32_t y = bandStart(minyclip, rows); y < maxyclip; y += rows->step) {
		float const fully = (float) y + 0.5f;
		while (fully > ledge->v2->y && fully < vs[maxv].y) {
			++ledge;
		}
		while (fully > redge->v2->y && fully < vs[maxv].y) {
			++redge;
		}
		float const startx = ledge->v1->x + (fully - ledge->v1->y) * ledge->dxdy;
		float const stopx = redge->v1->x + (fully - redge->v1->y) * redge->dxdy;
		int32_t istartx = roundCoordinate(startx), istopx = roundCoordinate(stopx);
		if (istartx > istopx) {
			int32_t const s = istartx;
			istartx = istopx;
			istopx = s;
		}
		float start[3], dpdx[3];
		float const ldy = fully - ledge->v1->y, rdy = fully - redge->v1->y;
		float const oox = 1.0f / (stopx - startx);
		for (int i = 0; i < 3; i++) {
			float const lparam = ledge->v1->p[i] + ldy * ledge->dpdy[i];
			float const rparam = redge->v1->p[i] + rdy * redge->dpdy[i];
			dpdx[i] = (rparam - lparam) * oox;
			start[i] = lparam + ((float) istartx + 0.5f - startx) * dpdx[i];
		}
		if (istartx < clip->minX) {
			for (int i = 0; i < 3; i++) {
				start[i] += (float) (clip->minX - istartx) * dpdx[i];
			}
			istartx = clip->minX;
		}
		if (istopx > clip->maxX) {
			istopx = clip->maxX + 1;
		}
		if (istartx >= istopx) {
			istartx = istopx = 0;
		}
		span(r, y, istartx, istopx, start, dpdx);
	}
}

// One polygon (MAME's model2_3d_render), projected already, made ready to draw. fresh: its u and v are
// still to be divided by z (once only: in place).
static void render3d(struct Poly* poly, bool fresh) {
	struct Ready* const r = &ready[readyCount++];
	r->poly = poly;
	r->renderer = (poly->texheader[0] >> 13) & 3;
	int const renderer = r->renderer;
	struct Rect vp = {
		poly->viewport[0] + d.rendX, poly->viewport[2] + d.rendX,
		(384 - poly->viewport[3]) + d.rendY, (384 - poly->viewport[1]) + d.rendY,
	};
	// vp &= the screen
	vp.minX = vp.minX > 0 ? vp.minX : 0;
	vp.maxX = vp.maxX < WIDTH - 1 ? vp.maxX : WIDTH - 1;
	vp.minY = vp.minY > 0 ? vp.minY : 0;
	vp.maxY = vp.maxY < HEIGHT - 1 ? vp.maxY : HEIGHT - 1;

	r->vp = vp;
	struct Obj obj;
	memset(&obj, 0, sizeof(obj));
	obj.checker = (poly->texheader[0] >> 15) & 1;
	obj.lumabase = (uint32_t) (poly->texheader[1] & 0xff) << 7;
	obj.colorbase = (poly->texheader[3] >> 6) & 0x3ff;
	obj.luma = poly->luma;
	obj.texlod = poly->texlod;
	if (renderer & 2) {
		obj.texmirrorx = (poly->texheader[0] >> 8) & 1;
		obj.texmirrory = (poly->texheader[0] >> 9) & 1;
		obj.texwrapx = (poly->texheader[0] >> 6) & 1 & ~obj.texmirrorx;
		obj.texwrapy = (poly->texheader[0] >> 7) & 1 & ~obj.texmirrory;
		obj.sheet[0] = (poly->texheader[2] & 0x1000) ? 1 : 0;
		obj.sheet[1] = (poly->texheader[2] & 0x1000) ? 0 : 1;
		obj.texwidth = 32u << ((poly->texheader[0] >> 0) & 0x7);
		obj.texheight = 32u << ((poly->texheader[0] >> 3) & 0x7);
		obj.texx = 32u * ((poly->texheader[2] >> 0) & 0x3f);
		obj.texy = 32u * ((poly->texheader[2] >> 6) & 0x1f);
		obj.utex = (poly->texheader[0] >> 12) & 1;
		obj.utexminlod = (poly->texheader[0] >> 10) & 3;
		obj.utexx = ((poly->texheader[2] >> 13) & 1) * 128u;
		obj.utexy = ((poly->texheader[2] >> 14) & 3) * 128u;
		for (int i = 0; fresh && i < poly->n; i++) {
			struct Vtx* p = &poly->v[i];
			p->PZ = 1.0f / (p->PZ + FLT_MIN);
			p->PU = p->PU * p->PZ * (1.0f / 8.0f);
			p->PV = p->PV * p->PZ * (1.0f / 8.0f);
		}
	}
	r->obj = obj;
}

// The polygons made ready, on the band's rows, then the band's rows of the picture over out.
static void drawPolygons(const struct Rows* rows, uint32_t* out) {
	for (int i = 0; i < readyCount; i++) {
		const struct Ready* const r = &ready[i];
		const struct Poly* const poly = r->poly;
		if (poly->n == 3) {
			renderTriangle(r, rows, &poly->v[0], &poly->v[1], &poly->v[2]);
		} else {
			renderPolygon(r, rows, poly->v, poly->n);
		}
	}
	for (int y = rows->first; y < HEIGHT; y += rows->step) {
		for (int x = 0; x < WIDTH; x++) {
			uint32_t const c = v.dest[y * WIDTH + x];
			if (c) {
				out[y * WIDTH + x] = c & 0xffffff;
			}
		}
	}
}

// Two bands, the even rows on a thread of their own (model2VideoBands), the odd ones here.
static bool twoBands;

void model2VideoBands(bool on) {
	twoBands = on && mdlThreadStart(MDL_THREAD_DRAW2);
	if (!twoBands) {
		mdlThreadStop(MDL_THREAD_DRAW2);
	}
}

static void project(struct Poly* poly) {
	for (int i = 0; i < poly->n; i++) {
		struct Vtx* p = &poly->v[i];
		p->x = (float) (d.crtcX + poly->center[0]) + (p->x / (p->PZ + FLT_MIN));
		p->y = (float) ((384 - poly->center[1]) + d.crtcY) - (p->y / (p->PZ + FLT_MIN));
	}
}

// What a field does with the polygons (preparePolygons): nothing, the last list's picture again, or a new
// list's, made ready.
enum { POLYS_NONE = M2_POLYS_NONE, POLYS_AGAIN = M2_POLYS_AGAIN, POLYS_NEW = M2_POLYS_NEW };

// Where fields go for the GPU (model2VideoScene), or NULL.
static struct Model2Scene* gpuScene;

static int preparePolygons(void) {
	if (v.renderDone) {
		if (!redraw || !listKept) {
			return POLYS_AGAIN;  // no new list: the last one's picture again
		}
		if (!gpuScene) {
			memset(v.dest, 0, sizeof(v.dest));
			memset(fill, 0, sizeof(fill));
		}
		redraw = false;
		return POLYS_NEW;
	}
	if (v.polyCount == 0) {
		return POLYS_NONE;
	}
	if (!gpuScene) {
		memset(v.dest, 0, sizeof(v.dest));
		memset(fill, 0, sizeof(fill));
	}
	readyCount = 0;
	for (int window = v.curWindow; window >= 0; window--) {
		for (int32_t z = v.minZ; z <= v.maxZ; z++) {
			for (int32_t k = sorted[z]; k != NO_POLY; k = polys[k].next) {
				if (polys[k].window == window) {
					project(&polys[k]);
					render3d(&polys[k], true);
				}
			}
		}
	}
	listKept = true;
	return POLYS_NEW;
}

// ---- Save states

// The last picture's polygons as they were drawn, first to last, in a state's v.dest: LIST_MARK (no
// pixel of dest's has it), how many, then each one's PolyHead and corners.
enum { LIST_MARK = 0x4c594c50 };
struct PolyHead {
	int32_t texlod;
	uint16_t texheader[4];
	int16_t viewport[4];
	uint8_t n, luma;
	uint16_t zero;
};

// Whether none of a polygon is in its window, by two pixels or more.
static bool outside(const struct Ready* r) {
	int left = 0, right = 0, above = 0, below = 0;
	int const n = r->poly->n;
	for (int i = 0; i < n; i++) {
		const struct Vtx* const p = &r->poly->v[i];
		left += p->x < (float) (r->vp.minX - 2);
		right += p->x > (float) (r->vp.maxX + 2);
		above += p->y < (float) (r->vp.minY - 2);
		below += p->y > (float) (r->vp.maxY + 2);
	}
	return left == n || right == n || above == n || below == n;
}

static void keepList(uint8_t* dest) {
	size_t at = 2 * sizeof(uint32_t);
	uint32_t count = 0;
	for (int i = 0; i < readyCount; i++) {
		const struct Poly* const poly = ready[i].poly;
		if (ready[i].renderer == 1 || poly->n < 3 || outside(&ready[i])) {
			continue;  // (nothing drawn)
		}
		size_t const corners = poly->n * sizeof(struct Vtx);
		if (at + sizeof(struct PolyHead) + corners > sizeof(v.dest)) {
			break;  // (the last drawn, behind the others)
		}
		struct PolyHead head = {.texlod = poly->texlod, .n = poly->n, .luma = poly->luma};
		memcpy(head.texheader, poly->texheader, sizeof(head.texheader));
		memcpy(head.viewport, poly->viewport, sizeof(head.viewport));
		memcpy(dest + at, &head, sizeof(head));
		memcpy(dest + at + sizeof(head), poly->v, corners);
		at += sizeof(head) + corners;
		count++;
	}
	uint32_t const mark[2] = {LIST_MARK, count};
	memcpy(dest, mark, sizeof(mark));
}

static void takeList(void) {
	const uint8_t* const dest = (const uint8_t*) v.dest;
	size_t at = 2 * sizeof(uint32_t);
	readyCount = 0;
	for (uint32_t i = 0; i < v.dest[1] && i < MAX_POLYGONS; i++) {
		struct PolyHead head;
		if (at + sizeof(head) > sizeof(v.dest)) {
			break;
		}
		memcpy(&head, dest + at, sizeof(head));
		at += sizeof(head);
		size_t const corners = head.n * sizeof(struct Vtx);
		if (head.n < 3 || head.n > 8 || at + corners > sizeof(v.dest)) {
			break;
		}
		struct Poly* const poly = &polys[i];
		memset(poly, 0, sizeof(*poly));
		poly->n = head.n;
		poly->luma = head.luma;
		poly->texlod = head.texlod;
		memcpy(poly->texheader, head.texheader, sizeof(head.texheader));
		memcpy(poly->viewport, head.viewport, sizeof(head.viewport));
		memcpy(poly->v, dest + at, corners);
		at += corners;
		render3d(poly, false);
	}
	memset(v.dest, 0, sizeof(v.dest));
}

void model2VideoStateSave(void* data) {
	memcpy(data, &v, sizeof(v));
	if (v.renderDone && listKept && (gpuScene || redraw)) {
		keepList((uint8_t*) data + ((const uint8_t*) v.dest - (const uint8_t*) &v));
	}
}

void model2VideoStateLoad(const void* data) {
	memcpy(&v, data, sizeof(v));
	for (int i = 0; i < 0x10000; i++) {
		sorted[i] = NO_POLY;
	}
	redraw = v.renderDone;
	listKept = v.renderDone && v.dest[0] == LIST_MARK;
	if (listKept) {
		d.rendX = v.rendX;
		d.rendY = v.rendY;
		takeList();
	}
}

// The frame buffer, drawn straight (the render mode's test bit)
static void drawFramebuffer(uint32_t* out, uint64_t frame) {
	const uint8_t* fb = D->frameBuffer[frame & 1];
	int const xoffs = -d.crtcX, yoffs = (512 - 384) - d.crtcY;
	for (int y = 0; y < HEIGHT - 1; y++) {
		for (int x = 0; x < WIDTH - 1; x++) {
			uint32_t const w = le16(fb + 2 * (size_t) ((uint32_t) ((x + xoffs) + (y + yoffs) * 512) & 0x3ffff));
			uint8_t const r = (uint8_t) xlat(0x0080 / 2 + ((w >> 5) & 0x1f) * 0x100);
			uint8_t const g = (uint8_t) xlat(0x4080 / 2 + ((w >> 10) & 0x1f) * 0x100);
			uint8_t const b = (uint8_t) xlat(0x8080 / 2 + ((w >> 0) & 0x1f) * 0x100);
			out[y * WIDTH + x] = (uint32_t) gammaTable[r] << 16 | (uint32_t) gammaTable[g] << 8 | gammaTable[b];
		}
	}
}

void model2VideoDrawBegin(const struct Model2VideoRam* ram) {
	if (v.paletteDirty) {
		for (int i = 0; i < 0x1000; i++) {
			v.pens[i] = tilePen(ram->colorXlat, le16(ram->palette + 2 * i));
		}
	}
	memcpy(d.pens, v.pens, sizeof(d.pens));
	d.crtcX = v.crtcX;
	d.crtcY = v.crtcY;
	d.rendX = v.rendX;
	d.rendY = v.rendY;
}

// The field's rows from rows->first, every rows->step-th: the back tile layers, the polygons (polys, from
// preparePolygons) or the frame buffer, then the front tile layers.
static struct {
	uint32_t* out;
	int polys;
	bool renderTest;
	uint64_t frame;
} field;

static void drawRows(const struct Rows* rows) {
	uint32_t* const out = field.out;
	for (int y = rows->first; y < HEIGHT; y += rows->step) {
		for (int x = 0; x < WIDTH; x++) {
			out[y * WIDTH + x] = d.pens[0];
		}
	}
	model1VideoDrawLayer(out, 6, true, rows->first, rows->step);
	model1VideoDrawLayer(out, 4, true, rows->first, rows->step);
	model1VideoDrawLayer(out, 2, false, rows->first, rows->step);
	model1VideoDrawLayer(out, 0, false, rows->first, rows->step);
	if (field.renderTest) {
		drawFramebuffer(out, field.frame);  // (all rows: never in two bands)
	} else if (field.polys == POLYS_NEW) {
		drawPolygons(rows, out);
	} else if (field.polys == POLYS_AGAIN) {
		for (int y = rows->first; y < HEIGHT; y += rows->step) {
			for (int x = 0; x < WIDTH; x++) {
				uint32_t const c = v.dest[y * WIDTH + x];
				if (c) {
					out[y * WIDTH + x] = c & 0xffffff;
				}
			}
		}
	}
	model1VideoDrawLayer(out, 7, false, rows->first, rows->step);
	model1VideoDrawLayer(out, 5, false, rows->first, rows->step);
	model1VideoDrawLayer(out, 3, false, rows->first, rows->step);
	model1VideoDrawLayer(out, 1, false, rows->first, rows->step);
}

static void evenRows(void) {
	drawRows(&(struct Rows) {0, 2});
}

void model2VideoScene(struct Model2Scene* scene) {
	gpuScene = scene;
	redraw = v.renderDone;  // (the last picture is where it was drawn)
}

// The polygons made ready, as triangles for the GPU, with the shades of the colors they use.
static void sceneCorners(struct Model2Scene* s) {
	static uint32_t shaded[1024 / 32];  // the colors whose shades are in s->colors this field
	memset(shaded, 0, sizeof(shaded));
	s->cornerCount = 0;
	s->colorFirst = 1024;
	s->colorEnd = 0;
	for (int i = 0; i < readyCount; i++) {
		const struct Ready* const r = &ready[i];
		const struct Poly* const poly = r->poly;
		if (r->renderer == 1 || poly->n < 3) {
			continue;  // translucent and untextured: nothing drawn
		}
		const struct Obj* const o = &r->obj;
		uint32_t const color = o->colorbase & 0x3ff;
		if (!(shaded[color >> 5] & 1u << (color & 31))) {
			shaded[color >> 5] |= 1u << (color & 31);
			uint32_t const c = le16(D->palette + 2 * ((o->colorbase + 0x1000) & 0x1fff));
			uint32_t const cr = 0x0000 / 2 + (((c >> 0) & 0x1f) << 8);
			uint32_t const cg = 0x4000 / 2 + (((c >> 5) & 0x1f) << 8);
			uint32_t const cb = 0x8000 / 2 + (((c >> 10) & 0x1f) << 8);
			for (uint32_t l = 0; l < 64; l++) {
				s->colors[color * 64 + l] = outColor(cr, cg, cb, l);
			}
			s->colorFirst = color < s->colorFirst ? color : s->colorFirst;
			s->colorEnd = color + 1 > s->colorEnd ? color + 1 : s->colorEnd;
		}
		uint32_t const need = s->cornerCount + 3 * (uint32_t) (poly->n - 2);
		if (need > s->cornerSpace) {
			uint32_t const space = need * 2 > 4096 ? need * 2 : 4096;
			struct Model2Corner* const grown = realloc(s->corners, space * sizeof(*grown));
			if (!grown) {
				return;
			}
			s->corners = grown;
			s->cornerSpace = space;
		}
		uint32_t const wlog = (uint32_t) __builtin_ctz(o->texwidth ? o->texwidth >> 5 : 1);
		uint32_t const hlog = (uint32_t) __builtin_ctz(o->texheight ? o->texheight >> 5 : 1);
		uint32_t const a0 = wlog << M2_TEX_WIDTH | hlog << M2_TEX_HEIGHT | (uint32_t) o->texwrapx << M2_TEX_WRAP_X |
			(uint32_t) o->texwrapy << M2_TEX_WRAP_Y | (uint32_t) o->texmirrorx << M2_TEX_MIRROR_X |
			(uint32_t) o->texmirrory << M2_TEX_MIRROR_Y | (uint32_t) o->utex << M2_TEX_MICRO |
			(uint32_t) o->utexminlod << M2_TEX_MICRO_LOD | o->sheet[0] << M2_TEX_SHEET | (uint32_t) o->checker << M2_TEX_CHECKER |
			(uint32_t) r->renderer << M2_TEX_RENDERER;
		struct Model2Corner c = {
			.a = {a0, o->texx | o->texy << 16, o->utexx | o->utexy << 16, (uint32_t) o->texlod},
			.b = {(uint32_t) r->vp.minX | (uint32_t) r->vp.maxX << 16, (uint32_t) r->vp.minY | (uint32_t) r->vp.maxY << 16,
				color | o->lumabase << 16, o->luma},
		};
		for (int t = 1; t + 1 < poly->n; t++) {
			int const at[3] = {0, t, t + 1};
			for (int k = 0; k < 3; k++) {
				const struct Vtx* const p = &poly->v[at[k]];
				c.x = p->x;
				c.y = p->y;
				c.z = p->p[0];
				c.u = p->p[1];
				c.v = p->p[2];
				s->corners[s->cornerCount++] = c;
			}
		}
	}
}

// A field for the GPU (gpuScene): the tile layers behind and in front of the polygons, and the polygons.
static void drawScene(bool renderTest, uint64_t frame) {
	struct Model2Scene* const s = gpuScene;
	for (int i = 0; i < WIDTH * HEIGHT; i++) {
		s->back[i] = d.pens[0];
		s->front[i] = 0xff000000u;
	}
	model1VideoDrawLayer(s->back, 6, true, 0, 1);
	model1VideoDrawLayer(s->back, 4, true, 0, 1);
	model1VideoDrawLayer(s->back, 2, false, 0, 1);
	model1VideoDrawLayer(s->back, 0, false, 0, 1);
	if (renderTest) {
		drawFramebuffer(s->back, frame);
	}
	model1VideoDrawLayer(s->front, 7, false, 0, 1);
	model1VideoDrawLayer(s->front, 5, false, 0, 1);
	model1VideoDrawLayer(s->front, 3, false, 0, 1);
	model1VideoDrawLayer(s->front, 1, false, 0, 1);
	s->polys = renderTest ? POLYS_NONE : preparePolygons();
	if (s->polys == POLYS_NEW) {
		sceneCorners(s);
		v.renderDone = true;
	} else if (s->polys == POLYS_AGAIN && !listKept) {
		// Only the CPU's picture is here, from a state it made.
		s->polys = POLYS_NONE;
		for (int i = 0; i < WIDTH * HEIGHT; i++) {
			if (v.dest[i]) {
				s->back[i] = v.dest[i] & 0xffffff;
			}
		}
	}
	s->luma = D->luma;
	s->texture[0] = D->texture[0];
	s->texture[1] = D->texture[1];
}

void model2VideoDraw(const struct Model2VideoRam* ram, bool renderTest, uint64_t frame, uint32_t* out) {
	D = ram;
	struct Model1VideoRam tiles = {.tile = ram->tile, .chars = ram->chars};
	model1VideoTilesBegin(&tiles, d.pens);
	if (gpuScene) {
		drawScene(renderTest, frame);
		return;
	}
	field.out = out;
	field.renderTest = renderTest;
	field.frame = frame;
	field.polys = renderTest ? POLYS_NONE : preparePolygons();
	if (twoBands && !renderTest) {
		model1VideoTilesAll();
		mdlThreadRun(MDL_THREAD_DRAW2, evenRows);
		drawRows(&(struct Rows) {1, 2});
		mdlThreadWait(MDL_THREAD_DRAW2);
	} else {
		drawRows(&(struct Rows) {0, 1});
	}
	if (field.polys == POLYS_NEW) {
		v.renderDone = true;
	}
}
