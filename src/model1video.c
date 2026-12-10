/* Copyright (c) Olivier Galibert
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * The tile layers follow MAME 0.289's segaic24.cpp, the polygons its model1_v.cpp (both BSD-3-Clause,
 * copyright Olivier Galibert); see LICENSES/BSD-3-Clause-MAME.txt. */

// Model 1's picture, as MAME draws it: the System 24 tile layers in two groups, the polygons between
// them, and the polygons the display list marks to go over the second group.
//
// The tile chip has four 512x512 maps of 8x8 characters, paired (0 with 1, 2 with 3). Each pair shows
// one map or the other in each 8-pixel block of the screen, by a window mask, or (in its special modes)
// splits the screen between them at a line or a column. A map's tiles each say which of the two
// drawings they are in (bit 15), so each map is drawn twice: its tiles without the bit under the
// polygons, those with it over them.
//
// The polygons: the V60 writes a display list of commands (viewport, matrix, light, objects); an
// object points into the polygon ROM (or a RAM the list fills) at a strip of quads that share edges,
// each with its normal. The quads are transformed, culled, lit, clipped to the view and drawn flat, the
// farthest first, sorted again at each new viewport. This is MAME's simulation of what the board's two
// other MB86233s do, not a model of them.
//
// Integer overflow wraps here, as on the x86 MAME runs on (the file is built with -fwrapv), and a float
// out of an int's range converts to INT32_MIN as x86 converts it. Where MAME would read or write past an
// array (the display list asking for it), the read gives 0, the write is dropped, and the count says so.

#include "model1video.h"

#include "inline.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
	WIDTH = 496,
	HEIGHT = 384,
	FRAC_SHIFT = 16,
	MOIRE = 0x01000000,  // a quad drawn on every other pixel (a checkerboard)
	COLOR_RAM_WORDS = 0x100000 - 0x40000,  // MAME's tgp_ram: addresses 0x40000-0xfffff
	// MAME after 0.289: "presumed to be the 4x 32Kx8 SRAMs at IC34-IC37 on the memory board", uploads
	// wrapping in it (0.289 allocated 0x400000 words); the sets use under 0x600.
	POLY_RAM_WORDS = 0x8000,
	POINTS = 1 << 16,  // the sets use under 13000 a field
	QUADS = 1 << 15,  // and under 3000
	LIST_COMMANDS_MOST = 1 << 16,  // a list walked further than this has no end
};

struct LightParam {
	float a, d, s;  // ambient, diffuse, specular
	int32_t p;      // the specular power's code
};

struct View {
	int32_t xc, yc, x1, y1, x2, y2;
	float zoomx, zoomy, viewx, viewy;
	float aBottom, aTop, aLeft, aRight;
	float vxx, vyy, vzz, ayy, ayyc, ayys;
	float translation[12];
	float light[3];
	struct LightParam lightparams[256];
	bool specEnable;
};

struct Model1Video {
	uint16_t colorRam[COLOR_RAM_WORDS];  // what each texture address gives: a palette index and mode
	uint32_t polyRam[POLY_RAM_WORDS];    // polygons the lists upload (an object's address with 0x800000)
	struct View view;
};

static struct Model1Video video;
struct Model1VideoCounts model1VideoCounts;

#define view (video.view)

size_t model1VideoStateSize(void) {
	return sizeof(video);
}

void model1VideoStateSave(void* data) {
	memcpy(data, &video, sizeof(video));
}

void model1VideoStateLoad(const void* data) {
	memcpy(&video, data, sizeof(video));
}

void model1VideoPower(void) {
	memset(&video, 0, sizeof(video));
}

// ---- What the drawing reads

static const struct Model1VideoRam* R;
static const uint8_t* list;  // the display list being drawn
static uint32_t penTable[0x2000];
static const uint32_t* pens = penTable;  // the tile layers' (Model 2 gives its own)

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

// A float to an int as x86 converts it (cvttss2si): out of range, or NaN, gives INT32_MIN.
static inline int32_t toInt(float f) {
	return f >= -2147483648.0f && f < 2147483648.0f ? (int32_t) f : INT32_MIN;
}

static inline float minf(float a, float b) {  // std::min(a, b)
	return b < a ? b : a;
}

static inline float maxf(float a, float b) {  // std::max(a, b)
	return a < b ? b : a;
}

static inline int pal5bit(int v) {
	return v << 3 | v >> 2;
}

// The palette's pens: xBGR 5-5-5, at half brightness where bit 15 is clear.
static void makePens(void) {
	for (int i = 0; i < 0x2000; i++) {
		uint16_t const v = le16(R->palette + 2 * i);
		int r = pal5bit(v & 0x1f), g = pal5bit((v >> 5) & 0x1f), b = pal5bit((v >> 10) & 0x1f);
		if (!(v & 0x8000)) {
			r >>= 1;
			g >>= 1;
			b >>= 1;
		}
		penTable[i] = (uint32_t) r << 16 | (uint32_t) g << 8 | (uint32_t) b;
	}
}

static inline uint32_t readi(int adr) {
	return le16(list + 2 * (adr & 0x7fff)) | (uint32_t) le16(list + 2 * ((adr + 1) & 0x7fff)) << 16;
}

static inline int16_t readi16(int adr) {
	return (int16_t) le16(list + 2 * (adr & 0x7fff));
}

static inline float readf(int adr) {
	return u2f(readi(adr));
}

static inline uint16_t colorAt(uint32_t texAdr) {
	uint32_t const i = texAdr - 0x40000;
	if (i < COLOR_RAM_WORDS) {
		return video.colorRam[i];
	}
	model1VideoCounts.badAddresses++;
	return 0;
}

static bool polyFromRam;

static inline uint32_t polyAt(uint32_t i) {
	if (polyFromRam) {
		if (i < POLY_RAM_WORDS) {
			return video.polyRam[i];
		}
	} else if ((uint64_t) i * 4 + 4 <= R->polyRomSize) {
		return le32(R->polyRom + (size_t) i * 4);
	}
	model1VideoCounts.badAddresses++;
	return 0;
}

static inline float polyF(uint32_t i) {
	return u2f(polyAt(i));
}

// ---- The tile layers

static inline uint16_t tileWord(uint32_t i) {
	return le16(R->tile + 2 * i);
}

static inline uint16_t charWord(uint32_t i) {
	return le16(R->chars + 2 * i);
}

#define ALLOW_ALL UINT64_MAX

// The tiles of each map's rows that are in its second drawing (bit 15 of their words), a bit a column: a
// row's are made when a field first reads it (rowPriAt has the field they were made in).
static uint64_t rowPri[4][64];
static uint32_t rowPriAt[4][64];
static uint32_t fieldsDrawn;

static inline uint64_t rowPriority(int map, int r) {
	if (rowPriAt[map][r] != fieldsDrawn) {
		uint32_t const base = (uint32_t) map * 0x1000 + (uint32_t) r * 64;
		uint64_t pri = 0;
		for (int c = 0; c < 64; c++) {
			pri |= (uint64_t) (tileWord(base + (uint32_t) c) >> 15) << c;
		}
		rowPri[map][r] = pri;
		rowPriAt[map][r] = fieldsDrawn;
	}
	return rowPri[map][r];
}

static inline int lowestBit(uint64_t v) {
#if defined(__GNUC__)
	return __builtin_ctzll(v);
#else
	int n = 0;
	for (; !(v & 1); v >>= 1) {
		n++;
	}
	return n;
#endif
}

// One line of a map, at the screen's x0 to x1 (not included), its source line sy and the screen's x
// plus xoff its column (both wrapping at 512). allow has a bit for each 8-pixel block of the screen
// (62 of them) that the window mask gives to this map (all of them in the special modes). In the
// normal mode a pixel is drawn where its block is allowed and either opaque is asked for or the pixel
// isn't pen 0 and its tile is in this drawing (tpri); in the special modes (MAME's tilemap draw), where
// its tile is in this drawing and either opaque is asked for or it isn't pen 0. A tile's row at a time.
// (Made in four kinds below, for the modes and opaque or not: each a loop of its own.)
static ALWAYS_INLINE void tileSpan(uint32_t* row, int map, int sy, int xoff, int x0, int x1, int tpri,
	bool opaque, uint64_t allow, bool special) {
	if (x0 >= x1) {
		return;
	}
	uint32_t const base = (uint32_t) map * 0x1000 + (uint32_t) (sy >> 3) * 64;
	uint32_t const fine = (uint32_t) (sy & 7) * 2;
	bool const anyTile = opaque && !special;  // every tile is drawn, whichever drawing it is in
	// Where every block from x0 to x1 is allowed (always in the special modes), no pixel needs the test.
	int const lo = x0 >> 3, hi = (x1 - 1) >> 3;
	uint64_t const span = (UINT64_MAX >> (63 - hi)) & ~(((uint64_t) 1 << lo) - 1);
	bool const every = (allow & span) == span;
	// The tiles from x0 to x1 (at most 63, so no column twice), a bit each from the first, at column c0
	// with its first sub pixels left of x0; then only those in this drawing.
	int const sx0 = (x0 + xoff) & 511;
	int const c0 = sx0 >> 3, sub = sx0 & 7;
	int const tiles = ((x1 - x0 - 1 + sub) >> 3) + 1;
	uint64_t want = UINT64_MAX;
	if (!anyTile) {
		uint64_t const pri = rowPriority(map, sy >> 3);
		want = tpri ? pri : ~pri;
		if (c0) {
			want = want >> c0 | want << (64 - c0);
		}
	}
	want &= tiles >= 64 ? UINT64_MAX : ((uint64_t) 1 << tiles) - 1;
	while (want) {
		int const k = lowestBit(want);
		want &= want - 1;
		int const shift = k ? 0 : sub;
		int const x = x0 - sub + 8 * k + shift;
		int run = 8 - shift;
		if (run > x1 - x) {
			run = x1 - x;
		}
		// Where some blocks aren't allowed: the one or two this tile's pixels fall in.
		bool tileEvery = every;
		if (!every) {
			uint64_t const first = allow >> (x >> 3) & 1, last = allow >> ((x + run - 1) >> 3) & 1;
			if (!(first | last)) {
				continue;
			}
			tileEvery = first & last;
		}
		uint16_t const val = tileWord(base + (uint32_t) ((c0 + k) & 63));
		uint32_t const w = (uint32_t) (val & 0x3fff) * 16 + fine;
		uint32_t bits = (uint32_t) charWord(w) << 16 | charWord(w + 1);
		if (bits || opaque) {
			const uint32_t* const pal = pens + ((val >> 7) & 0xff) * 16;
			bits <<= 4 * shift;
			uint32_t* const p = row + x;
			if (tileEvery && opaque) {
				for (int n = 0; n < run; n++, bits <<= 4) {
					p[n] = pal[bits >> 28];
				}
			} else if (tileEvery) {
				for (int n = 0; n < run; n++, bits <<= 4) {
					uint32_t const pen = bits >> 28;
					if (pen) {
						p[n] = pal[pen];
					}
				}
			} else {
				for (int i = x; i < x + run; i++, bits <<= 4) {
					uint32_t const pen = bits >> 28;
					if ((pen || opaque) && (allow >> (i >> 3) & 1)) {
						row[i] = pal[pen];
					}
				}
			}
		}
	}
}

static OUT_OF_LINE void spanNormal(uint32_t* row, int map, int sy, int xoff, int tpri, uint64_t allow) {
	tileSpan(row, map, sy, xoff, 0, WIDTH, tpri, false, allow, false);
}

static OUT_OF_LINE void spanNormalOpaque(uint32_t* row, int map, int sy, int xoff, int tpri, uint64_t allow) {
	tileSpan(row, map, sy, xoff, 0, WIDTH, tpri, true, allow, false);
}

static OUT_OF_LINE void spanSpecial(uint32_t* row, int map, int sy, int xoff, int x0, int x1, int tpri) {
	tileSpan(row, map, sy, xoff, x0, x1, tpri, false, ALLOW_ALL, true);
}

static OUT_OF_LINE void spanSpecialOpaque(uint32_t* row, int map, int sy, int xoff, int x0, int x1, int tpri) {
	tileSpan(row, map, sy, xoff, x0, x1, tpri, true, ALLOW_ALL, true);
}

// A line of the special modes.
static inline void specialSpan(uint32_t* row, int map, int sy, int xoff, int x0, int x1, int tpri, bool opaque) {
	if (opaque) {
		spanSpecialOpaque(row, map, sy, xoff, x0, x1, tpri);
	} else {
		spanSpecial(row, map, sy, xoff, x0, x1, tpri);
	}
}

static inline uint16_t reverse16(uint16_t v) {
	v = (uint16_t) ((v >> 1 & 0x5555) | (v & 0x5555) << 1);
	v = (uint16_t) ((v >> 2 & 0x3333) | (v & 0x3333) << 2);
	v = (uint16_t) ((v >> 4 & 0x0f0f) | (v & 0x0f0f) << 4);
	return (uint16_t) (v >> 8 | v << 8);
}

// The blocks of a line the window mask gives to the even map of a pair (win false) or the odd one: each
// word of the mask has the first of its 16 blocks in its top bit, set for the odd map.
static uint64_t windowBlocks(uint32_t maskBase, int y, bool win) {
	uint64_t allow = 0;
	for (int i = 0; i < 4; i++) {
		uint16_t const m = tileWord(maskBase + (uint32_t) y * 4 + (uint32_t) i);
		allow |= (uint64_t) reverse16(win ? m : (uint16_t) ~m) << (i * 16);
	}
	return allow & (((uint64_t) 1 << (WIDTH / 8)) - 1);
}

// MAME's segas24_tile_device::draw_common for layer (0 to 7: the map's number times two, plus which
// of its two drawings).
static void drawLayer(uint32_t* out, int layer, bool opaque, int first, int step) {
	uint16_t hscr = tileWord(0x5000 + (layer >> 1));
	uint16_t vscr = tileWord(0x5004 + (layer >> 1));
	uint16_t const ctrl = tileWord(0x5004 + ((layer >> 1) & 2));
	uint32_t const maskBase = layer & 4 ? 0x6800 : 0x6000;
	int const tpri = layer & 1;
	layer >>= 1;

	if (vscr & 0x8000) {
		return;  // the layer is off
	}

	if (ctrl & 0x6000) {
		// The special modes: the pair is split between its two maps at a line or a column.
		if (layer & 1) {
			return;
		}
		int const sy0 = vscr & 0x1ff;
		int const mode = (ctrl & 0x6000) >> 13;
		if (hscr & 0x8000) {
			uint32_t const hscrtb = 0x4000 + 0x200 * (uint32_t) layer;
			if (mode == 1) {
				int const v = (-vscr) & 0x1ff;
				int l = layer;
				if (!((-vscr) & 0x200)) {
					l ^= 1;
				}
				for (int y = first; y < HEIGHT; y += step) {
					int const l1 = y >= v ? l ^ 1 : l;
					int const h = tileWord(hscrtb + y) & 0x1ff;
					specialSpan(out + y * WIDTH, l1, (y + sy0) & 511, -h, 0, WIDTH, tpri, opaque);
				}
			} else {
				for (int y = first; y < HEIGHT; y += step) {
					uint16_t const hs = tileWord(hscrtb + y);
					int const h = hs & 0x1ff;
					int const l1 = hs & 0x200 ? layer : layer ^ 1;
					int const split = h < WIDTH ? h : WIDTH;
					specialSpan(out + y * WIDTH, l1, (y + sy0) & 511, -h, 0, split, tpri, opaque);
					specialSpan(out + y * WIDTH, l1 ^ 1, (y + sy0) & 511, -h, split, WIDTH, tpri, opaque);
				}
			}
		} else {
			int const h = hscr & 0x1ff;
			if (mode == 1) {
				int const v = (-vscr) & 0x1ff;
				int const l = (-vscr) & 0x200 ? layer : layer ^ 1;
				for (int y = first; y < HEIGHT; y += step) {
					specialSpan(out + y * WIDTH, y < v ? l : l ^ 1, (y + sy0) & 511, -h, 0, WIDTH, tpri, opaque);
				}
			} else {
				int const l = hscr & 0x200 ? layer : layer ^ 1;
				int const split = h < WIDTH ? h : WIDTH;
				for (int y = first; y < HEIGHT; y += step) {
					specialSpan(out + y * WIDTH, l, (y + sy0) & 511, -h, 0, split, tpri, opaque);
					specialSpan(out + y * WIDTH, l ^ 1, (y + sy0) & 511, -h, split, WIDTH, tpri, opaque);
				}
			}
		}
		return;
	}

	// The normal mode: the window mask picks the map, each 8-pixel block of the screen; the odd map of
	// the pair takes the blocks whose bit is set.
	bool const win = layer & 1;
	uint32_t const hscrtb = 0x4000 + 0x200 * (uint32_t) layer;
	int const sy0 = vscr & 0x1ff;
	for (int y = first; y < HEIGHT; y += step) {
		uint64_t const allow = windowBlocks(maskBase, y, win);
		if (allow) {
			// With bit 15 of the scroll, each line has its own (the vertical scroll still counts lines).
			int const xoff = (-(hscr & 0x8000 ? tileWord(hscrtb + y) : hscr)) & 0x1ff;
			if (opaque) {
				spanNormalOpaque(out + y * WIDTH, layer, (sy0 + y) & 511, xoff, tpri, allow);
			} else {
				spanNormal(out + y * WIDTH, layer, (sy0 + y) & 511, xoff, tpri, allow);
			}
		}
	}
}

// ---- The polygons

struct Point {
	float x, y, z;
	int32_t sx, sy;  // on the screen
};

struct Quad {
	struct Point* p[4];
	float z;  // what it sorts by
	int32_t col;
};

static struct Point points[POINTS + 1];  // the last is where points go once the rest are used
static struct Quad quads[QUADS];
static struct Quad* order[QUADS];
static struct Quad* orderTmp[QUADS];
static uint32_t pointCount, quadCount;
static bool full;  // out of points or quads: the field's polygons from here on are dropped

static struct Point* newPoint(void) {
	if (pointCount < POINTS) {
		return &points[pointCount++];
	}
	full = true;
	return &points[POINTS];
}

static void pushQuad(const struct Quad* q) {
	if (full || quadCount == QUADS) {
		full = true;
		model1VideoCounts.dropped++;
		return;
	}
	quads[quadCount++] = *q;
}

static void transformPoint(struct Point* p) {
	const float* t = view.translation;
	struct Point const q = *p;
	float const xx = t[0] * q.x + t[3] * q.y + t[6] * q.z + t[9] + view.vxx;
	p->y = t[1] * q.x + t[4] * q.y + t[7] * q.z + t[10] + view.vyy;
	float const zz = t[2] * q.x + t[5] * q.y + t[8] * q.z + t[11] + view.vzz;
	p->x = view.ayyc * xx - view.ayys * zz;
	p->z = view.ayys * xx + view.ayyc * zz;
}

static inline float dot3(const float* a, const float* b) {
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void transformVector(float* p) {
	const float* t = view.translation;
	float const q[3] = {p[0], p[1], p[2]};
	float const row1[3] = {t[0], t[3], t[6]}, row2[3] = {t[1], t[4], t[7]}, row3[3] = {t[2], t[5], t[8]};
	p[0] = dot3(q, row1);
	p[1] = dot3(q, row2);
	p[2] = dot3(q, row3);
}

static void normalize3(float* v) {  // glm::normalize
	float const inv = 1.0f / sqrtf(dot3(v, v));
	v[0] *= inv;
	v[1] *= inv;
	v[2] *= inv;
}

static float viewDeterminant(const struct Point* p1, const struct Point* p2, const struct Point* p3) {
	float const x1 = p2->x - p1->x, y1 = p2->y - p1->y, z1 = p2->z - p1->z;
	float const x2 = p3->x - p1->x, y2 = p3->y - p1->y, z2 = p3->z - p1->z;
	return p1->x * (y1 * z2 - y2 * z1) + p1->y * (z1 * x2 - z2 * x1) + p1->z * (x1 * y2 - x2 * y1);
}

static void projectPoint(struct Point* p) {
	float const xx = p->x / p->z, yy = p->y / p->z;
	p->sx = toInt(view.xc + (xx * view.zoomx + view.viewx));
	p->sy = toInt(view.yc - (yy * view.zoomy + view.viewy));
}

static void projectPointDirect(struct Point* p) {
	p->sx = toInt(view.xc + p->x);
	p->sy = toInt(view.yc - p->y);
}

static void recomputeFrustum(void) {
	view.aLeft = (view.x1 - view.xc - view.viewx) / view.zoomx;
	view.aRight = (view.x2 - view.xc - view.viewx) / view.zoomx;
	view.aBottom = (-view.y1 + view.yc - view.viewy) / view.zoomy;
	view.aTop = (-view.y2 + view.yc - view.viewy) / view.zoomy;
}

// The four planes of the view, bottom, top, left and right: whether a point is outside one, and where
// the edge from p1 to p2 crosses it.
static bool clipOut(int plane, const struct Point* p) {
	switch (plane) {
	case 0:
		return p->y > p->z * view.aBottom;
	case 1:
		return p->y < p->z * view.aTop;
	case 2:
		return p->x < p->z * view.aLeft;
	default:
		return p->x > p->z * view.aRight;
	}
}

static void clipAt(int plane, struct Point* pt, const struct Point* p1, const struct Point* p2) {
	float t;
	if (plane < 2) {
		float const a = plane == 0 ? view.aBottom : view.aTop;
		t = (p2->z * a - p2->y) / ((p2->z - p1->z) * a - (p2->y - p1->y));
	} else {
		float const a = plane == 2 ? view.aLeft : view.aRight;
		t = (p2->z * a - p2->x) / ((p2->z - p1->z) * a - (p2->x - p1->x));
	}
	pt->x = p1->x * t + p2->x * (1 - t);
	pt->y = p1->y * t + p2->y * (1 - t);
	pt->z = p1->z * t + p2->z * (1 - t);
	projectPoint(pt);
}

static void clipPushQuad(int level, const struct Quad* q);

static void clipPushNext(int level, const struct Quad* q, struct Point* p1, struct Point* p2, struct Point* p3,
	struct Point* p4) {
	struct Quad const c = {{p1, p2, p3, p4}, q->z, q->col};
	clipPushQuad(level + 1, &c);
}

// MAME's fclip_push_quad: clipped against each plane in turn, a quad left with a corner cut off made
// a quad and a triangle (a quad with two corners the same).
static void clipPushQuad(int level, const struct Quad* q) {
	if (level == 4) {
		pushQuad(q);
		return;
	}
	bool out[4];
	for (int i = 0; i < 4; i++) {
		out[i] = clipOut(level, q->p[i]);
	}
	if (!out[0] && !out[1] && !out[2] && !out[3]) {
		clipPushQuad(level + 1, q);
		return;
	}
	if (out[0] && out[1] && out[2] && out[3]) {
		return;
	}
	int i;
	for (i = 0; i < 4; i++) {
		if (out[i] && !out[(i - 1) & 3]) {
			break;
		}
	}
	struct Point* pt[4];
	bool out2[4];
	for (int j = 0; j < 4; j++) {
		pt[j] = q->p[(i + j) & 3];
		out2[j] = out[(i + j) & 3];
	}
	// pt[0] is out and pt[3] isn't.
	if (out2[1]) {
		if (out2[2]) {
			struct Point* pi1 = newPoint();
			clipAt(level, pi1, pt[2], pt[3]);
			struct Point* pi2 = newPoint();
			clipAt(level, pi2, pt[3], pt[0]);
			clipPushNext(level, q, pi1, pt[3], pi2, pi2);
		} else {
			struct Point* pi1 = newPoint();
			clipAt(level, pi1, pt[1], pt[2]);
			struct Point* pi2 = newPoint();
			clipAt(level, pi2, pt[3], pt[0]);
			clipPushNext(level, q, pi1, pt[2], pt[3], pi2);
		}
	} else if (out2[2]) {
		struct Point* pi1 = newPoint();
		clipAt(level, pi1, pt[0], pt[1]);
		struct Point* pi2 = newPoint();
		clipAt(level, pi2, pt[1], pt[2]);
		clipPushNext(level, q, pi1, pt[1], pi2, pi2);
		pi1 = newPoint();
		clipAt(level, pi1, pt[2], pt[3]);
		pi2 = newPoint();
		clipAt(level, pi2, pt[3], pt[0]);
		clipPushNext(level, q, pi1, pt[3], pi2, pi2);
	} else {
		struct Point* pi1 = newPoint();
		clipAt(level, pi1, pt[0], pt[1]);
		struct Point* pi2 = newPoint();
		clipAt(level, pi2, pt[3], pt[0]);
		clipPushNext(level, q, pi1, pt[1], pt[2], pt[3]);
		clipPushNext(level, q, pt[3], pi2, pi1, pi1);
	}
}

static float min4f(float a, float b, float c, float d) {
	float m = a;
	if (b < m) {
		m = b;
	}
	if (c < m) {
		m = c;
	}
	if (d < m) {
		m = d;
	}
	return m;
}

static float max4f(float a, float b, float c, float d) {
	float m = a;
	if (b > m) {
		m = b;
	}
	if (c > m) {
		m = c;
	}
	if (d > m) {
		m = d;
	}
	return m;
}

static float computeSpecular(const float* normal, float diffuse, int lmode) {
	if (!view.specEnable) {
		return 0.0f;
	}
	const struct LightParam* lp = &view.lightparams[lmode];
	if (lp->p == 0 || lp->s <= 0.0f) {
		return 0.0f;
	}
	// The reflected light's z, 2(N.L)N.z - L.z, raised to a power of two the power's code picks.
	float s = (2.0f * diffuse * normal[2]) - view.light[2];
	if (s <= 0.0f) {
		return 0.0f;
	}
	if (lp->p >= 2) {
		s *= s;
	}
	if (lp->p >= 4) {
		s *= s;
	}
	if (lp->p >= 7) {
		s *= s;
	}
	return minf(s * lp->s, 1.0f);
}

// A quad's color: the texture address's palette entry, its channels shaded by the board's tables at
// lumval (0 to 0x3f).
static int32_t shade(uint16_t texData, int lumval, bool blink) {
	uint16_t const color = le16(R->palette + 2 * (0x1000 | (texData & 0x3ff)));
	int r = color & 0x1f, g = (color >> 5) & 0x1f, b = (color >> 10) & 0x1f;
	if (blink) {
		int const t = b;  // b to g to r to b
		b = r;
		r = g;
		g = t;
	}
	r = (le16(R->colorXlat + 2 * ((r << 8) | lumval | 0x0000)) >> 3) & 0x1f;
	g = (le16(R->colorXlat + 2 * ((g << 8) | lumval | 0x2000)) >> 3) & 0x1f;
	b = (le16(R->colorXlat + 2 * ((b << 8) | lumval | 0x4000)) >> 3) & 0x1f;
	return pal5bit(r) << 16 | pal5bit(g) << 8 | pal5bit(b);
}

static inline int clampLum(int lumval) {
	lumval >>= 2;  // MAME: "there must be a luma translation table somewhere"
	return lumval > 0x3f ? 0x3f : lumval < 0 ? 0 : lumval;
}

// An object: a strip of quads at polyAdr (in the ROM, or the RAM with 0x800000), each made of the last
// one's two points and two new ones, its colors from texAdr on in the color RAM. oldZ is the depth a
// quad that sorts by "the last one's" takes, kept across objects (MAME's note: a set's objects rely on
// it).
static void pushObject(uint32_t texAdr, uint32_t polyAdr, uint32_t size, float* oldZ) {
	// An object with its colors or polygons out of range isn't drawn, as in MAME after 0.289 (one set
	// sends a color address of 0xffffffff, and in an explosion both addresses from the wrong halves of
	// a table's 8-byte entries; 0.289 skipped only the first, and read past its RAM for the others).
	if (texAdr + 1 - 0x40000 > COLOR_RAM_WORDS || size >= 0x1000000) {
		model1VideoCounts.badAddresses++;
		return;
	}
	polyFromRam = polyAdr & 0x800000;
	polyAdr &= 0x7fffff;
	uint64_t const polyLimit = polyFromRam ? POLY_RAM_WORDS : R->polyRomSize / 4;
	if (polyAdr + 6 > polyLimit) {
		model1VideoCounts.badAddresses++;
		return;
	}
	if (!size) {
		size = 0xffffffff;
	}

	struct Point* oldP0 = newPoint();
	struct Point* oldP1 = newPoint();
	oldP0->x = polyF(polyAdr + 0);
	oldP0->y = polyF(polyAdr + 1);
	oldP0->z = polyF(polyAdr + 2);
	oldP1->x = polyF(polyAdr + 3);
	oldP1->y = polyF(polyAdr + 4);
	oldP1->z = polyF(polyAdr + 5);
	transformPoint(oldP0);
	transformPoint(oldP1);
	if (oldP0->z > 0) {
		projectPoint(oldP0);
	} else {
		oldP0->sx = oldP0->sy = 0;
	}
	if (oldP1->z > 0) {
		projectPoint(oldP1);
	} else {
		oldP1->sx = oldP1->sy = 0;
	}
	polyAdr += 6;

	for (uint32_t i = 0; i < size && !full; i++) {
		if (polyAdr + 10 > polyLimit) {
			model1VideoCounts.badAddresses++;
			break;
		}
		uint32_t const flags = polyAt(polyAdr);
		int const type = flags & 3;
		if (!type) {
			break;
		}
		if (flags & 0x00001000) {
			texAdr++;
		}
		// Bit 22 picks the second bank of light parameters.
		int const lightmode = ((flags >> 17) & 15) | ((flags & 0x00400000) ? 0x80 : 0);

		struct Point* p0 = newPoint();
		struct Point* p1 = newPoint();
		float vn[3] = {polyF(polyAdr + 1), polyF(polyAdr + 2), polyF(polyAdr + 3)};
		p0->x = polyF(polyAdr + 4);
		p0->y = polyF(polyAdr + 5);
		p0->z = polyF(polyAdr + 6);
		p1->x = polyF(polyAdr + 7);
		p1->y = polyF(polyAdr + 8);
		p1->z = polyF(polyAdr + 9);
		if (type == 2) {
			p1->x = p0->x;
			p1->y = p0->y;
			p1->z = p0->z;
		}
		int const link = (flags >> 8) & 3;

		transformVector(vn);
		transformPoint(p0);
		transformPoint(p1);
		if (p0->z > 0) {
			projectPoint(p0);
		} else {
			p0->sx = p0->sy = 0;
		}
		if (p1->z > 0) {
			projectPoint(p1);
		} else {
			p1->sx = p1->sy = 0;
		}

		if (link && ((flags & 0x00004000) || !(viewDeterminant(oldP1, oldP0, p0) > 0))) {
			normalize3(vn);
			struct Quad q = {{oldP1, oldP0, p0, p1}, 0, 0};
			switch ((flags >> 10) & 3) {
			case 0:
				q.z = *oldZ;
				break;
			case 1:
				q.z = *oldZ = min4f(oldP1->z, oldP0->z, p0->z, p1->z);
				break;
			case 2:
				q.z = *oldZ = max4f(oldP1->z, oldP0->z, p0->z, p1->z);
				break;
			default:
				q.z = 0.0f;
				break;
			}

			float const dif = dot3(vn, view.light);
			float const spec = computeSpecular(vn, dif, lightmode);
			const struct LightParam* lp = &view.lightparams[lightmode];
			float const ln = lp->a + lp->d * maxf(0.0f, dif) + spec;
			int lumval = toInt(255.0f * minf(1.0f, ln));
			// Bits 10 and 11 of the color word: bit 10 a flat element drawn unlit (a radar's blips, the
			// HUD's text), and mode 1 blinks, rotating the channels every other field.
			uint16_t const texData = colorAt(texAdr);
			lumval = clampLum(lumval);
			if (texData & 0x400) {
				lumval = 0x3f;
			}
			q.col = shade(texData, lumval, ((texData >> 10) & 3) == 1 && (R->frame & 1));
			if (flags & 0x00002000) {
				q.col |= MOIRE;
			}
			clipPushQuad(0, &q);
		}

		polyAdr += 10;
		switch (link) {
		case 0:
		case 2:
			oldP0 = p0;
			oldP1 = p1;
			break;
		case 1:
			oldP1 = p0;
			break;
		case 3:
			oldP0 = p1;
			break;
		}
	}
}

// Direct polygons: already on the screen (their x and y offset by the viewport's center), not clipped
// to the view's planes, with their own brightness and depth.
static int pushDirect(int listOffset) {
	uint32_t texAdr = readi(listOffset + 2);
	struct Point* oldP0 = newPoint();
	struct Point* oldP1 = newPoint();
	oldP0->x = readf(listOffset + 2 + 4);
	oldP0->y = readf(listOffset + 2 + 6);
	oldP0->z = readf(listOffset + 2 + 8);
	oldP1->x = readf(listOffset + 2 + 12);
	oldP1->y = readf(listOffset + 2 + 14);
	oldP1->z = readf(listOffset + 2 + 16);
	projectPointDirect(oldP0);
	projectPointDirect(oldP1);
	listOffset += 18;

	while (!full) {
		uint32_t const flags = readi(listOffset + 2);
		int const type = flags & 3;
		if (!type) {
			break;
		}
		if (flags & 0x00001000) {
			texAdr++;
		}
		struct Point* p0 = newPoint();
		struct Point* p1 = newPoint();
		uint32_t const lum = readi(listOffset + 2 + 2);
		float z;
		if (type == 2) {
			p0->x = readf(listOffset + 2 + 6);
			p0->y = readf(listOffset + 2 + 8);
			p0->z = readf(listOffset + 2 + 10);
			z = p0->z;
			*p1 = *p0;
			listOffset += 12;
		} else {
			p0->x = readf(listOffset + 2 + 6);
			p0->y = readf(listOffset + 2 + 8);
			p0->z = readf(listOffset + 2 + 10);
			p1->x = readf(listOffset + 2 + 14);
			p1->y = readf(listOffset + 2 + 16);
			p1->z = readf(listOffset + 2 + 18);
			z = readf(listOffset + 2 + 12);
			listOffset += 20;
		}
		int const link = (flags >> 8) & 3;
		projectPointDirect(p0);
		projectPointDirect(p1);

		if (link) {
			struct Quad q = {{oldP1, oldP0, p0, p1}, z, 0};
			int const lumval = clampLum(toInt((float) (lum >> 24) * 2.0f));
			uint16_t const texData = colorAt(texAdr);
			q.col = shade(texData, lumval, false);
			bool skip = false;
			if (flags & 0x00002000) {
				q.col |= MOIRE;
				// MAME: a checkerboard of pen 0 fades toward the backdrop (pen 0 of the palette), and
				// a degenerate one (all four corners one point) isn't drawn.
				if ((texData & 0x3ff) == 0) {
					q.col = MOIRE | (int32_t) (pens[0] & 0xffffff);
				}
				skip = q.p[0]->sx == q.p[1]->sx && q.p[1]->sx == q.p[2]->sx && q.p[2]->sx == q.p[3]->sx &&
					q.p[0]->sy == q.p[1]->sy && q.p[1]->sy == q.p[2]->sy && q.p[2]->sy == q.p[3]->sy;
			}
			if (!skip) {
				pushQuad(&q);
			}
		}

		switch (link) {
		case 0:
		case 2:
			oldP0 = p0;
			oldP1 = p1;
			break;
		case 1:
			oldP1 = p0;
			break;
		case 3:
			oldP0 = p1;
			break;
		}
	}
	return listOffset + 4;
}

static int skipDirect(int listOffset) {
	listOffset += 18;
	for (int n = 0;; n++) {
		if (n == LIST_COMMANDS_MOST) {
			model1VideoCounts.listsCut++;
			break;
		}
		uint32_t const flags = readi(listOffset + 2);
		int const type = flags & 3;
		if (!type) {
			break;
		}
		listOffset += type == 2 ? 12 : 20;
	}
	return listOffset + 4;
}

// ---- Drawing the quads

static ALWAYS_INLINE void drawHline(uint32_t* out, int x1, int x2, int y, int32_t color) {
	uint32_t* const base = out + y * WIDTH;
	uint32_t const c = (uint32_t) color & 0xffffff;
	if (color & MOIRE) {
		for (; x1 <= x2; x1++) {
			if (!((x1 ^ y) & 1)) {
				base[x1] = c;
			}
		}
	} else {
		for (; x1 <= x2; x1++) {
			base[x1] = c;
		}
	}
}

static void fillSlope(uint32_t* out, int32_t color, int32_t x1, int32_t x2, int32_t sl1, int32_t sl2, int32_t y1,
	int32_t y2, int32_t* nx1, int32_t* nx2) {
	if (y1 > view.y2) {
		return;
	}
	if (y2 <= view.y1) {
		int32_t const delta = y2 - y1;
		*nx1 = x1 + delta * sl1;
		*nx2 = x2 + delta * sl2;
		return;
	}
	if (y2 > view.y2) {
		y2 = view.y2 + 1;
	}
	if (y1 < view.y1) {
		int32_t const delta = view.y1 - y1;
		x1 += delta * sl1;
		x2 += delta * sl2;
		y1 = view.y1;
	}
	if (x1 > x2 || (x1 == x2 && sl1 > sl2)) {
		int32_t t = x1;
		x1 = x2;
		x2 = t;
		t = sl1;
		sl1 = sl2;
		sl2 = t;
		int32_t* tp = nx1;
		nx1 = nx2;
		nx2 = tp;
	}
	while (y1 < y2) {
		if (y1 >= view.y1) {
			int xx1 = x1 >> FRAC_SHIFT;
			int xx2 = x2 >> FRAC_SHIFT;
			if (xx1 <= view.x2 || xx2 >= view.x1) {
				if (xx1 < view.x1) {
					xx1 = view.x1;
				}
				if (xx2 > view.x2) {
					xx2 = view.x2;
				}
				drawHline(out, xx1, xx2, y1, color);
			}
		}
		x1 += sl1;
		x2 += sl2;
		y1++;
	}
	*nx1 = x1;
	*nx2 = x2;
}

static void fillLine(uint32_t* out, int32_t color, int32_t y, int32_t x1, int32_t x2) {
	int xx1 = x1 >> FRAC_SHIFT;
	int xx2 = x2 >> FRAC_SHIFT;
	if (y > view.y2 || y < view.y1) {
		return;
	}
	if (xx1 <= view.x2 || xx2 >= view.x1) {
		if (xx1 < view.x1) {
			xx1 = view.x1;
		}
		if (xx2 > view.x2) {
			xx2 = view.x2;
		}
		drawHline(out, xx1, xx2, y, color);
	}
}

// A wire (a quad with only two different corners on the screen): a line, clipped to the viewport
// (MAME's Liang-Barsky clip), then Bresenham's.
static void drawWireframeLine(uint32_t* out, int x1, int y1, int x2, int y2, uint32_t color, bool moire) {
	double const lx1 = x1, ly1 = y1;
	double const cdx = (double) x2 - lx1, cdy = (double) y2 - ly1;
	double const p[4] = {-cdx, cdx, -cdy, cdy};
	double const q[4] = {lx1 - view.x1, view.x2 - lx1, ly1 - view.y1, view.y2 - ly1};
	double t0 = 0.0, t1 = 1.0;
	for (int i = 0; i < 4; i++) {
		if (p[i] == 0.0) {
			if (q[i] < 0.0) {
				return;
			}
		} else {
			double const t = q[i] / p[i];
			if (p[i] < 0.0) {
				t0 = t > t0 ? t : t0;
			} else {
				t1 = t < t1 ? t : t1;
			}
		}
	}
	if (t0 > t1) {
		return;
	}
	if (t1 < 1.0) {
		x2 = (int) lround(lx1 + t1 * cdx);
		y2 = (int) lround(ly1 + t1 * cdy);
	}
	if (t0 > 0.0) {
		x1 = (int) lround(lx1 + t0 * cdx);
		y1 = (int) lround(ly1 + t0 * cdy);
	}
	int const dx = abs(x2 - x1), dy = abs(y2 - y1);
	int const sx = x1 < x2 ? 1 : -1, sy = y1 < y2 ? 1 : -1;
	int err = dx - dy;
	for (;;) {
		if (x1 >= 0 && x1 < WIDTH && y1 >= 0 && y1 < HEIGHT && (!moire || !((x1 ^ y1) & 1))) {
			out[y1 * WIDTH + x1] = color;
		}
		if (x1 == x2 && y1 == y2) {
			break;
		}
		int const e2 = 2 * err;
		if (e2 > -dy) {
			err -= dy;
			x1 += sx;
		}
		if (e2 < dx) {
			err += dx;
			y1 += sy;
		}
	}
}

static inline int32_t sdiv(int32_t a, int32_t b) {
	if (b == -1) {
		return (int32_t) (0u - (uint32_t) a);
	}
	return b ? a / b : 0;
}

// MAME's fill_quad: flat, a scanline at a time, walking down the two sides from the top corner.
static void fillQuad(uint32_t* out, const struct Quad* q) {
	int32_t color = q->col;
	if (color < 0) {
		color = -1 - color;
	}

	{
		int const ax = q->p[0]->sx, ay = q->p[0]->sy;
		int bx = ax, by = ay, ndist = 1;
		for (int i = 1; i < 4; i++) {
			int const vx = q->p[i]->sx, vy = q->p[i]->sy;
			if (vx == ax && vy == ay) {
				continue;
			}
			if (ndist == 1) {
				bx = vx;
				by = vy;
				ndist = 2;
			} else if (vx != bx || vy != by) {
				ndist = 3;
				break;
			}
		}
		if (ndist == 2) {
			drawWireframeLine(out, ax, ay, bx, by, (uint32_t) color & 0xffffff, (color & MOIRE) != 0);
			return;
		}
	}

	struct {
		int32_t x, y;
	} p[8];
	for (int i = 0; i < 4; i++) {
		p[i].x = p[i + 4].x = q->p[i]->sx << FRAC_SHIFT;
		p[i].y = p[i + 4].y = q->p[i]->sy;
	}
	int pmin = 0, pmax = 0;
	for (int i = 1; i < 4; i++) {
		if (p[i].y < p[pmin].y) {
			pmin = i;
		}
		if (p[i].y > p[pmax].y) {
			pmax = i;
		}
	}
	int32_t cury = p[pmin].y;
	int32_t limy = p[pmax].y;
	int32_t x1, x2;
	if (cury == limy) {
		x1 = x2 = p[0].x;
		for (int i = 1; i < 4; i++) {
			if (p[i].x < x1) {
				x1 = p[i].x;
			}
			if (p[i].x > x2) {
				x2 = p[i].x;
			}
		}
		fillLine(out, color, cury, x1, x2);
		return;
	}
	if (cury > view.y2 || limy <= view.y1) {
		return;
	}
	if (limy > view.y2) {
		limy = view.y2;
	}

	int ps1 = pmin + 4;
	int ps2 = pmin;
	int32_t sl1 = 0, sl2 = 0;
#define IN_RANGE (ps1 >= 1 && ps2 <= 6)
	goto startup;
	for (;;) {
		if (p[ps1 - 1].y == p[ps2 + 1].y) {
			fillSlope(out, color, x1, x2, sl1, sl2, cury, p[ps1 - 1].y, &x1, &x2);
			cury = p[ps1 - 1].y;
			if (cury >= limy) {
				break;
			}
			ps1--;
			ps2++;
		startup:
			while (IN_RANGE && p[ps1 - 1].y == cury) {
				ps1--;
			}
			while (IN_RANGE && p[ps2 + 1].y == cury) {
				ps2++;
			}
			if (!IN_RANGE) {
				return;
			}
			x1 = p[ps1].x;
			x2 = p[ps2].x;
			sl1 = sdiv(x1 - p[ps1 - 1].x, cury - p[ps1 - 1].y);
			sl2 = sdiv(x2 - p[ps2 + 1].x, cury - p[ps2 + 1].y);
		} else if (p[ps1 - 1].y < p[ps2 + 1].y) {
			fillSlope(out, color, x1, x2, sl1, sl2, cury, p[ps1 - 1].y, &x1, &x2);
			cury = p[ps1 - 1].y;
			if (cury >= limy) {
				break;
			}
			ps1--;
			while (IN_RANGE && p[ps1 - 1].y == cury) {
				ps1--;
			}
			if (!IN_RANGE) {
				return;
			}
			x1 = p[ps1].x;
			sl1 = sdiv(x1 - p[ps1 - 1].x, cury - p[ps1 - 1].y);
		} else {
			fillSlope(out, color, x1, x2, sl1, sl2, cury, p[ps2 + 1].y, &x1, &x2);
			cury = p[ps2 + 1].y;
			if (cury >= limy) {
				break;
			}
			ps2++;
			while (IN_RANGE && p[ps2 + 1].y == cury) {
				ps2++;
			}
			if (!IN_RANGE) {
				return;
			}
			x2 = p[ps2].x;
			sl2 = sdiv(x2 - p[ps2 + 1].x, cury - p[ps2 + 1].y);
		}
	}
#undef IN_RANGE
	if (cury == limy) {
		fillLine(out, color, cury, x1, x2);
	}
}

// MAME's comp_quads: the farthest first, and in the order pushed where two are as far.
static inline bool before(const struct Quad* a, const struct Quad* b) {
	if (a->z < b->z) {
		return false;
	}
	if (a->z > b->z) {
		return true;
	}
	return a < b;
}

// A merge sort with MAME's comparison: the same order on every host (qsort's isn't, where a NaN depth
// makes the comparison inconsistent).
static void sortQuads(uint32_t n) {
	for (uint32_t i = 0; i < n; i++) {
		order[i] = &quads[i];
	}
	struct Quad** src = order;
	struct Quad** dst = orderTmp;
	for (uint32_t width = 1; width < n; width *= 2) {
		for (uint32_t lo = 0; lo < n; lo += 2 * width) {
			uint32_t const mid = lo + width < n ? lo + width : n;
			uint32_t const hi = lo + 2 * width < n ? lo + 2 * width : n;
			uint32_t a = lo, b = mid, k = lo;
			while (a < mid && b < hi) {
				dst[k++] = before(src[b], src[a]) ? src[b++] : src[a++];
			}
			while (a < mid) {
				dst[k++] = src[a++];
			}
			while (b < hi) {
				dst[k++] = src[b++];
			}
		}
		struct Quad** const t = src;
		src = dst;
		dst = t;
	}
	if (src != order) {
		memcpy(order, src, n * sizeof(*order));
	}
}

static void drawObjects(uint32_t* out) {
	if (quadCount) {
		sortQuads(quadCount);
		// The viewport, clipped to the screen.
		int32_t const saveX1 = view.x1, saveX2 = view.x2, saveY1 = view.y1, saveY2 = view.y2;
		view.x1 = view.x1 > 0 ? view.x1 : 0;
		view.x2 = view.x2 < WIDTH - 1 ? view.x2 : WIDTH - 1;
		view.y1 = view.y1 > 0 ? view.y1 : 0;
		view.y2 = view.y2 < HEIGHT - 1 ? view.y2 : HEIGHT - 1;
		for (uint32_t i = 0; i < quadCount; i++) {
			fillQuad(out, order[i]);
		}
		view.x1 = saveX1;
		view.x2 = saveX2;
		view.y1 = saveY1;
		view.y2 = saveY2;
	}
	if (quadCount > model1VideoCounts.quadsMost) {
		model1VideoCounts.quadsMost = quadCount;
	}
	if (pointCount > model1VideoCounts.pointsMost) {
		model1VideoCounts.pointsMost = pointCount;
	}
	quadCount = 0;
	pointCount = 0;
	full = false;
}

// ---- The display list

// The list drawn: unless bit 2 has them swap every other field, bit 3 picks it, and the drawing copies
// it to bit 6, which the V60 can read back.
static void selectList(uint16_t* ctl) {
	if (!(ctl[0] & 4)) {
		ctl[0] = (uint16_t) ((ctl[0] & ~0x40) | (ctl[0] & 8 ? 0x40 : 0));
	}
}

void model1VideoSelectList(uint16_t* listctl) {
	if ((listctl[1] & 0x1f) == 0x1f) {
		selectList(listctl);
	}
}

static void setCurrentRenderList(void) {
	selectList(R->listctl);
	list = R->list[R->listctl[0] & 0x40 ? 1 : 0];
}

enum { BELOW_HUD, ABOVE_HUD };

// A range of a list upload: the words of [adr, adr + len) that fall in an array of size words.
static void uploadRange(int adr, int len, uint32_t size, int* first, int* last) {
	int64_t lo = adr, hi = (int64_t) adr + len;
	if (len < 0) {
		hi = lo;
	}
	if (len > 0 && (lo < 0 || hi > size)) {
		model1VideoCounts.badAddresses++;
	}
	*first = (int) (lo < 0 ? 0 : lo > size ? size : lo) - adr;
	*last = (int) (hi < 0 ? 0 : hi > size ? size : hi) - adr;
}

// Walks the list for one of the two passes (MAME's tgp_render); whether it has objects for the pass
// above the HUD.
static bool listRender(uint32_t* out, int pass) {
	bool above = false;
	if ((R->listctl[1] & 0x1f) != 0x1f) {
		return false;
	}
	setCurrentRenderList();
	memset(view.translation, 0, sizeof(view.translation));
	view.translation[0] = view.translation[4] = view.translation[8] = 1.0f;
	float oldZ = 0;
	int lo = 0;
	for (int n = 0;; n++) {
		if (n == LIST_COMMANDS_MOST) {
			model1VideoCounts.listsCut++;
			break;
		}
		int const type = (int) readi(lo);
		switch (type) {
		case 0:
			lo += 2;
			continue;
		case 1:  // an object under the HUD
		case 0x41:  // an object over it (a radar's blips)
			if (type == 0x41) {
				above = true;
			}
			if (pass == (type == 1 ? BELOW_HUD : ABOVE_HUD)) {
				pushObject(readi(lo + 2), readi(lo + 4), readi(lo + 6), &oldZ);
			}
			lo += 8;
			continue;
		case 2:  // direct polygons, sorted with the objects under the HUD
			lo = pass == BELOW_HUD ? pushDirect(lo) : skipDirect(lo);
			continue;
		case 3: {  // a viewport: what is pushed so far is drawn first
			drawObjects(out);
			float const xc = readi16(lo + 4);
			float const yc = 383 - (readi16(lo + 6) - 39);
			float const x1 = readi16(lo + 8);
			float const y2 = 383 - (readi16(lo + 10) - 39);
			float const x2 = readi16(lo + 12);
			float const y1 = 383 - (readi16(lo + 14) - 39);
			view.xc = (int32_t) xc;
			view.yc = (int32_t) yc;
			view.x1 = (int32_t) x1;
			view.x2 = (int32_t) x2;
			view.y1 = (int32_t) y1;
			view.y2 = (int32_t) y2;
			recomputeFrustum();
			lo += 16;
			continue;
		}
		case 4: {  // the color RAM
			int const adr = (int) readi(lo + 2);
			int const len = (int) readi(lo + 4) + 1;
			int first, last;
			uploadRange(adr - 0x40000, len, COLOR_RAM_WORDS, &first, &last);
			for (int i = first; i < last; i++) {
				video.colorRam[adr - 0x40000 + i] = (uint16_t) readi16(lo + 6 + 2 * i);
			}
			lo += 6 + len * 2;
			continue;
		}
		case 5: {  // the polygon RAM
			int const adr = (int) readi(lo + 2);
			int const len = (int) readi(lo + 4);
			// Past the RAM's size, only the last words written stay (the same as writing all of them).
			for (int i = len > POLY_RAM_WORDS ? len - POLY_RAM_WORDS : 0; i < len; i++) {
				video.polyRam[((uint32_t) adr - 0x800000u + (uint32_t) i) & (POLY_RAM_WORDS - 1)] =
						readi((int) ((uint32_t) lo + 2u * (uint32_t) i + 6u));
			}
			if (len > 0 && (adr < 0x800000 || (int64_t) adr - 0x800000 + len > POLY_RAM_WORDS)) {
				model1VideoCounts.badAddresses++;  // wrapped
			} else if (len > 0 && (uint32_t) (adr - 0x800000 + len) > model1VideoCounts.polyRamMost) {
				model1VideoCounts.polyRamMost = (uint32_t) (adr - 0x800000 + len);
			}
			lo += 6 + len * 2;
			continue;
		}
		case 6: {  // light parameters
			int const adr = (int) readi(lo + 2);
			int const len = (int) readi(lo + 4);
			int first, last;
			uploadRange(adr, len, 256, &first, &last);
			for (int i = first; i < last; i++) {
				uint32_t const v = readi(lo + 6 + i * 2);
				struct LightParam* lp = &view.lightparams[i + adr];
				lp->d = (float) (v & 0xff) / 255.0f;
				lp->a = (float) ((v >> 8) & 0xff) / 255.0f;
				lp->s = (float) ((v >> 16) & 0xff) / 255.0f;
				lp->p = (v >> 24) & 0xff;
			}
			lo += 6 + len * 2;
			continue;
		}
		case 7:  // the mode: bit 0 turns the specular light on
			view.specEnable = readi(lo + 2) & 1;
			lo += 4;
			continue;
		case 8:
			lo += 4;
			continue;
		case 9:  // the zoom
			view.zoomx = readf(lo + 2) * 4;
			view.zoomy = readf(lo + 4) * 4;
			recomputeFrustum();
			lo += 6;
			continue;
		case 0xa: {  // the light's direction
			float l[3] = {readf(lo + 2), readf(lo + 4), readf(lo + 6)};
			normalize3(l);
			memcpy(view.light, l, sizeof(l));
			lo += 8;
			continue;
		}
		case 0xb:  // the matrix
			for (int i = 0; i < 12; i++) {
				view.translation[i] = readf(lo + 2 + 2 * i);
			}
			lo += 26;
			continue;
		case 0xc:  // the view's offset
			view.viewx = readf(lo + 2);
			view.viewy = readf(lo + 4);
			recomputeFrustum();
			lo += 6;
			continue;
		default:  // 0xf ends the list, as does a command MAME doesn't know
			break;
		}
		break;
	}
	drawObjects(out);
	return above;
}

static uint32_t hudSnapshot[WIDTH * HEIGHT];

void model1VideoRender(const struct Model1VideoRam* ram, uint32_t* out) {
	R = ram;
	pens = penTable;
	if (++fieldsDrawn == 0) {
		// (Every 2^32 fields: no row's tiles were made in field 0.)
		memset(rowPriAt, 0, sizeof(rowPriAt));
		fieldsDrawn = 1;
	}
	makePens();
	view.ayyc = (float) cos(view.ayy);
	view.ayys = (float) sin(view.ayy);

	for (int i = 0; i < WIDTH * HEIGHT; i++) {
		out[i] = pens[0];
	}
	// The second pair's first drawings opaque, then the first pair's; the polygons under the HUD; the
	// four second drawings (the HUD: a cockpit's struts, a radar's screen).
	drawLayer(out, 6, true, 0, 1);
	drawLayer(out, 4, true, 0, 1);
	drawLayer(out, 2, false, 0, 1);
	drawLayer(out, 0, false, 0, 1);
	bool const above = listRender(out, BELOW_HUD);
	drawLayer(out, 7, false, 0, 1);
	drawLayer(out, 5, false, 0, 1);
	drawLayer(out, 3, false, 0, 1);
	drawLayer(out, 1, false, 0, 1);

	// The objects over the HUD show only through its dark pixels (MAME's stencil: any channel above 8
	// is the HUD's). Without any, the second pass would leave the picture as it is.
	if (above) {
		memcpy(hudSnapshot, out, sizeof(hudSnapshot));
		listRender(out, ABOVE_HUD);
		for (int i = 0; i < WIDTH * HEIGHT; i++) {
			uint32_t const c = hudSnapshot[i];
			if (((c >> 16) & 0xff) > 8 || ((c >> 8) & 0xff) > 8 || (c & 0xff) > 8) {
				out[i] = c;
			}
		}
	}
}

// ---- The tile layers alone, for the original Model 2 board, which has the same tile chip

void model1VideoTilesBegin(const struct Model1VideoRam* ram, const uint32_t* tilePens) {
	R = ram;
	pens = tilePens;
	if (++fieldsDrawn == 0) {
		memset(rowPriAt, 0, sizeof(rowPriAt));
		fieldsDrawn = 1;
	}
}

void model1VideoDrawLayer(uint32_t* out, int layer, bool opaque, int first, int step) {
	drawLayer(out, layer, opaque, first, step);
}

void model1VideoTilesAll(void) {
	for (int map = 0; map < 4; map++) {
		for (int r = 0; r < 64; r++) {
			rowPriority(map, r);
		}
	}
}
