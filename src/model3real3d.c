/* Copyright (c) R. Belmont, Ville Linde, Aaron Giles, Vas Crabb, Ryan Holtz
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's model3_v.cpp and model3.cpp (interleave_vroms), the triangle setup and frustum
 * clipping of its poly.h, and the colour arithmetic of its rgbutil.h and rgbutil.cpp (all
 * BSD-3-Clause); see LICENSES/BSD-3-Clause-MAME.txt. */

// The Real3D's picture as MAME draws it. Where MAME's C++ leaves a result to the machine (a float
// converted to an integer out of range, its bilinear filter's rounding), it is done as MAME on x86-64
// does it, so that the pictures can be compared with MAME's on any machine. Where MAME reads or writes
// past the end of its memory, the access wraps or reads 0 instead (each noted where it is done).

#include "model3real3d.h"
#include "mdl.h"
#include "mdlthread.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#endif

enum {
	FB_W = 496,
	FB_H = 384,
	SHEET = 2048 * 1024,     // a texture sheet's texels
	TRI_BUFFER = 65000,      // MAME's TRI_BUFFER_SIZE and TRI_ALPHA_BUFFER_SIZE together
	MATRIX_STACK = 256,
	NODE_BUDGET = 1 << 20,   // culling nodes walked in a frame at most (MAME has no limit: a loop would hang it)
	VIEWPORT_DEPTH = 64,     // viewports linked before this one, at most (likewise)
};

// MAME's TRI_PARAM_*
enum {
	TP_PAGE = 0x1,
	TP_MIRROR_U = 0x2,
	TP_MIRROR_V = 0x4,
	TP_TEXTURE = 0x8,
	TP_ALPHA_TEST = 0x10,
	TP_COLOR_MOD = 0x20,
	TP_LIT = 0x40,  // lit (not luminous): the viewport's spotlight adds to its light
	TP_CLAMP_U = 0x100, TP_CLAMP_V = 0x200,  // its texture's last texel doesn't blend into its first (header word 3, bits 7 and 6 clear)
	TP_TEX_ALPHA = 0x80,  // its texture's own alpha used: a translucency mode bit (header word 6, bits 0-2)
};

uint64_t model3Real3dTriangles;

static int step;

// ---- Numbers as MAME has them

static inline float u2f(uint32_t v) {
	float f;
	memcpy(&f, &v, sizeof(f));
	return f;
}

// A float to an int as x86-64 converts it (cvttss2si): out of range, or NaN, gives INT32_MIN.
static inline int32_t toInt(float f) {
	return f >= -2147483648.0f && f < 2147483648.0f ? (int32_t) f : INT32_MIN;
}

// A float to a uint32_t as gcc does it on x86-64: converted to a 64-bit integer (cvttss2si), its low half.
static inline uint32_t toU32(float f) {
	return f > -9223372036854775808.0f && f < 9223372036854775808.0f ? (uint32_t) (uint64_t) (int64_t) f : 0;
}

// The four channels' arithmetic below is done four at a time with SSE2 (every x86-64) or NEON
// (every AArch64), with the same results as the plain C beside it, which other hosts use. The
// widths it needs: a channel times a weight of up to 256 fits 16 bits; the filter's second mix 32.

// rgbaint_t's scale_imm_and_clamp on each of the four channels (alpha too). A scale below 0 gives 0
// and one past 65535 gives 255 from any channel but 0, as 0 and 65535 do, so it is held to those.
static inline uint32_t scaleImm(uint32_t c, int32_t scale) {
	uint16_t const k = (uint16_t) (scale < 0 ? 0 : scale > 65535 ? 65535 : scale);
#if defined(__SSE2__)
	__m128i const z = _mm_setzero_si128(), c16 = _mm_unpacklo_epi8(_mm_cvtsi32_si128((int) c), z);
	__m128i const kk = _mm_set1_epi16((short) k);
	__m128i const lo = _mm_mullo_epi16(c16, kk), hi = _mm_mulhi_epu16(c16, kk);
	// (the product over 256 is past 255 just when its high half isn't 0)
	__m128i const over = _mm_andnot_si128(_mm_cmpeq_epi16(hi, z), _mm_set1_epi16(0xff));
	__m128i const r = _mm_or_si128(_mm_srli_epi16(lo, 8), over);
	return (uint32_t) _mm_cvtsi128_si32(_mm_packus_epi16(r, r));
#elif defined(__ARM_NEON)
	uint16x4_t const c16 = vget_low_u16(vmovl_u8(vreinterpret_u8_u32(vdup_n_u32(c))));
	uint16x4_t const q = vqshrn_n_u32(vmull_n_u16(c16, k), 8);
	return vget_lane_u32(vreinterpret_u32_u8(vqmovn_u16(vcombine_u16(q, q))), 0);
#else
	uint32_t o = 0;
	for (int s = 0; s < 32; s += 8) {
		uint32_t const r = (((c >> s) & 0xff) * k) >> 8;
		o |= (r > 255 ? 255 : r) << s;
	}
	return o;
#endif
}

// rgbaint_t's scale_and_clamp: each channel times the other's (never past 255).
static inline uint32_t scaleBy(uint32_t c, uint32_t by) {
#if defined(__SSE2__)
	__m128i const z = _mm_setzero_si128();
	__m128i const p = _mm_mullo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128((int) c), z),
		_mm_unpacklo_epi8(_mm_cvtsi32_si128((int) by), z));
	__m128i const r = _mm_srli_epi16(p, 8);
	return (uint32_t) _mm_cvtsi128_si32(_mm_packus_epi16(r, r));
#elif defined(__ARM_NEON)
	uint8x8_t const a = vreinterpret_u8_u32(vdup_n_u32(c)), b = vreinterpret_u8_u32(vdup_n_u32(by));
	uint8x8_t const r = vshrn_n_u16(vmull_u8(a, b), 8);
	return vget_lane_u32(vreinterpret_u32_u8(r), 0);
#else
	uint32_t o = 0;
	for (int s = 0; s < 32; s += 8) {
		o |= ((((c >> s) & 0xff) * ((by >> s) & 0xff)) >> 8) << s;
	}
	return o;
#endif
}

// rgbaint_t::bilinear_filter as its SSE2 version (x86-64's) rounds: each row's mix halved before the
// columns' mix (never past 255).
static inline uint32_t bilinear(uint32_t c00, uint32_t c01, uint32_t c10, uint32_t c11, uint8_t u, uint8_t v) {
#if defined(__SSE2__)
	__m128i const z = _mm_setzero_si128();
	__m128i const a = _mm_unpacklo_epi8(_mm_set_epi32(0, 0, (int) c10, (int) c00), z);
	__m128i const b = _mm_unpacklo_epi8(_mm_set_epi32(0, 0, (int) c11, (int) c01), z);
	// the top row's four channels, then the bottom's
	__m128i const rows = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(a,
		_mm_set1_epi16((short) (256 - u))), _mm_mullo_epi16(b, _mm_set1_epi16(u))), 1);
	// each channel's top and bottom side by side, times 256 - v and v, summed in 32 bits
	__m128i const tb = _mm_unpacklo_epi16(rows, _mm_srli_si128(rows, 8));
	__m128i const w = _mm_set1_epi32((int) ((uint32_t) v << 16 | (256u - v)));
	__m128i const r = _mm_srli_epi32(_mm_madd_epi16(tb, w), 15);
	__m128i const p = _mm_packs_epi32(r, r);
	return (uint32_t) _mm_cvtsi128_si32(_mm_packus_epi16(p, p));
#elif defined(__ARM_NEON)
	uint8x8_t const a = vreinterpret_u8_u32(vset_lane_u32(c10, vdup_n_u32(c00), 1));
	uint8x8_t const b = vreinterpret_u8_u32(vset_lane_u32(c11, vdup_n_u32(c01), 1));
	uint8x8_t const uu = vdup_n_u8(u);
	uint16x8_t const rows = vshrq_n_u16(vmlal_u8(vmlsl_u8(vshll_n_u8(a, 8), a, uu), b, uu), 1);
	uint32x4_t const r = vmlal_n_u16(vmull_n_u16(vget_low_u16(rows), (uint16_t) (256 - v)),
		vget_high_u16(rows), v);
	uint16x4_t const r16 = vshrn_n_u32(r, 15);
	return vget_lane_u32(vreinterpret_u32_u8(vmovn_u16(vcombine_u16(r16, r16))), 0);
#else
	uint32_t o = 0;
	for (int s = 0; s < 32; s += 8) {
		uint32_t const top = (((c00 >> s) & 0xff) * (256u - u) + ((c01 >> s) & 0xff) * u) >> 1;
		uint32_t const bot = (((c10 >> s) & 0xff) * (256u - u) + ((c11 >> s) & 0xff) * u) >> 1;
		o |= ((top * (256u - v) + bot * v) >> 15) << s;
	}
	return o;
#endif
}

// A pixel on its way through a textured span: its four channels in a vector register (16 bits each, never past
// 255) from the texels to the frame buffer, as moving it to a general register and back at every step costs more
// than the steps. Each step gives just what its uint32_t twin above or below gives.
#if defined(__SSE2__)
typedef __m128i Pixel;
static inline Pixel pixelOf(uint32_t c) {
	return _mm_unpacklo_epi8(_mm_cvtsi32_si128((int) c), _mm_setzero_si128());
}
static inline uint32_t pixelPack(Pixel p) {
	return (uint32_t) _mm_cvtsi128_si32(_mm_packus_epi16(p, p));
}
static inline uint32_t pixelAlpha(Pixel p) {
	return (uint32_t) _mm_extract_epi16(p, 3);
}
// bilinear, of two texels side by side and the two below them
static inline Pixel pixelBilinear(const uint32_t* top, const uint32_t* below, uint32_t u, uint32_t v) {
	__m128i const z = _mm_setzero_si128();
	__m128i const t = _mm_loadl_epi64((const __m128i*) top), b = _mm_loadl_epi64((const __m128i*) below);
	__m128i const both = _mm_unpacklo_epi32(t, b);  // 00, 10, 01, 11
	__m128i const rows = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(both, z),
		_mm_set1_epi16((short) (256 - u))), _mm_mullo_epi16(_mm_unpackhi_epi8(both, z), _mm_set1_epi16((short) u))), 1);
	__m128i const tb = _mm_unpacklo_epi16(rows, _mm_srli_si128(rows, 8));
	__m128i const r = _mm_srli_epi32(_mm_madd_epi16(tb, _mm_set1_epi32((int) (v << 16 | (256u - v)))), 15);
	return _mm_packs_epi32(r, r);
}
// (a * (256 - k) + b * k) / 256
static inline Pixel pixelMix(Pixel a, Pixel b, uint32_t k) {
	return _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(a, _mm_set1_epi16((short) (256 - k))),
		_mm_mullo_epi16(b, _mm_set1_epi16((short) k))), 8);
}
static inline Pixel pixelScaleBy(Pixel a, Pixel by) {
	return _mm_srli_epi16(_mm_mullo_epi16(a, by), 8);
}
static inline Pixel pixelScaleImm(Pixel a, int32_t scale) {
	__m128i const kk = _mm_set1_epi16((short) (uint16_t) (scale < 0 ? 0 : scale > 65535 ? 65535 : scale));
	__m128i const over = _mm_andnot_si128(_mm_cmpeq_epi16(_mm_mulhi_epu16(a, kk), _mm_setzero_si128()), _mm_set1_epi16(0xff));
	return _mm_or_si128(_mm_srli_epi16(_mm_mullo_epi16(a, kk), 8), over);
}
#elif defined(__ARM_NEON)
typedef uint16x4_t Pixel;
static inline Pixel pixelOf(uint32_t c) {
	return vget_low_u16(vmovl_u8(vreinterpret_u8_u32(vdup_n_u32(c))));
}
static inline uint32_t pixelPack(Pixel p) {
	return vget_lane_u32(vreinterpret_u32_u8(vmovn_u16(vcombine_u16(p, p))), 0);
}
static inline uint32_t pixelAlpha(Pixel p) {
	return vget_lane_u16(p, 3);
}
static inline Pixel pixelBilinear(const uint32_t* top, const uint32_t* below, uint32_t u, uint32_t v) {
	uint32x2x2_t const both = vtrn_u32(vld1_u32(top), vld1_u32(below));  // 00, 10 and 01, 11
	uint8x8_t const a = vreinterpret_u8_u32(both.val[0]), b = vreinterpret_u8_u32(both.val[1]), uu = vdup_n_u8((uint8_t) u);
	uint16x8_t const rows = vshrq_n_u16(vmlal_u8(vmlsl_u8(vshll_n_u8(a, 8), a, uu), b, uu), 1);
	return vshrn_n_u32(vmlal_n_u16(vmull_n_u16(vget_low_u16(rows), (uint16_t) (256 - v)), vget_high_u16(rows), (uint16_t) v), 15);
}
static inline Pixel pixelMix(Pixel a, Pixel b, uint32_t k) {
	return vshr_n_u16(vmla_n_u16(vmul_n_u16(a, (uint16_t) (256 - k)), b, (uint16_t) k), 8);
}
static inline Pixel pixelScaleBy(Pixel a, Pixel by) {
	return vshr_n_u16(vmul_u16(a, by), 8);
}
static inline Pixel pixelScaleImm(Pixel a, int32_t scale) {
	uint16_t const k = (uint16_t) (scale < 0 ? 0 : scale > 65535 ? 65535 : scale);
	return vmin_u16(vqshrn_n_u32(vmull_n_u16(a, k), 8), vdup_n_u16(255));
}
#else
typedef uint32_t Pixel;
static inline Pixel pixelOf(uint32_t c) {
	return c;
}
static inline uint32_t pixelPack(Pixel p) {
	return p;
}
static inline uint32_t pixelAlpha(Pixel p) {
	return p >> 24;
}
static inline Pixel pixelBilinear(const uint32_t* top, const uint32_t* below, uint32_t u, uint32_t v) {
	return bilinear(top[0], top[1], below[0], below[1], (uint8_t) u, (uint8_t) v);
}
static inline Pixel pixelMix(Pixel a, Pixel b, uint32_t k) {
	return (((((a & 0xff00ff) * (256 - k)) + ((b & 0xff00ff) * k)) >> 8) & 0xff00ff) |
		(((((a >> 8) & 0xff00ff) * (256 - k)) + (((b >> 8) & 0xff00ff) * k)) & 0xff00ff00);
}
static inline Pixel pixelScaleBy(Pixel a, Pixel by) {
	return scaleBy(a, by);
}
static inline Pixel pixelScaleImm(Pixel a, int32_t scale) {
	return scaleImm(a, scale);
}
#endif

static inline uint32_t pal1(uint32_t v) {
	return (v & 1) ? 0xff : 0;
}

static inline uint32_t pal4(uint32_t v) {
	return (v & 15) * 0x11;
}

static inline uint32_t pal5(uint32_t v) {
	v &= 31;
	return v << 3 | v >> 2;
}

static inline uint32_t argb(uint32_t a, uint32_t r, uint32_t g, uint32_t b) {
	return a << 24 | r << 16 | g << 8 | b;
}

// ---- The video ROMs (MAME's interleave_vroms): a 64 MB space of 16-bit words, the two regions' words
// eight at a time, each pair swapped; with 16 MB or less of them, the first half is zeros.

static const uint8_t *vrom1, *vrom2;
static uint32_t vrom1Size, vrom2Size, vromStart;

static inline uint32_t vrom16(uint32_t i) {
	if (i < vromStart || i >= 0x2000000) {
		return 0;
	}
	uint32_t const r = i - vromStart, x = r & 15;
	uint32_t const k = (((r >> 4) << 3) + (x & 7)) ^ 1;
	const uint8_t* const v = x < 8 ? vrom1 : vrom2;
	uint32_t const size = x < 8 ? vrom1Size : vrom2Size;
	return v && 2 * k + 1 < size ? (uint32_t) (v[2 * k] | v[2 * k + 1] << 8) : 0;  // (past the end: 0)
}

// A word's two halves are four bytes in a row of one region, the high half's first (vromStart is even,
// so both halves are in it, and in the same group of eight), read at once where all four are there.
static inline uint32_t vromWord(uint32_t w) {
	uint32_t const i = 2 * w;
	if (i >= vromStart && i < 0x2000000) {
		uint32_t const r = i - vromStart, x = r & 15;
		uint32_t const k = ((r >> 4) << 3) + (x & 7);  // the high half's
		const uint8_t* const v = x < 8 ? vrom1 : vrom2;
		uint32_t const size = x < 8 ? vrom1Size : vrom2Size;
		if (v && 2 * k + 3 < size) {
			uint32_t u;
			memcpy(&u, v + 2 * k, 4);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
			return u >> 16 | u << 16;
#else
			u = __builtin_bswap32(u);
			return u >> 16 | u << 16;
#endif
		}
	}
	return vrom16(i) | vrom16(i + 1) << 16;
}

// ---- Textures (MAME's write_texture16, write_texture8, real3d_upload_texture)

// Where a texture's data comes from: the FIFO's words, or the video ROMs from a word; as MAME reads them,
// 16 bits at a time, the low half of each word first.
struct TexSource {
	const uint32_t* words;  // NULL for the video ROMs
	uint32_t count;
	uint32_t vromAddress;
};

static inline uint32_t src16(const struct TexSource* s, uint32_t k) {
	if (!s->words) {
		return vrom16(2 * s->vromAddress + k);
	}
	uint32_t const w = k / 2;
	return w < s->count ? (s->words[w] >> ((k & 1) ? 16 : 0)) & 0xffff : 0;  // (past the FIFO: 0)
}

static const uint8_t decode16[64] = {
	0, 1, 4, 5, 8, 9, 12, 13, 2, 3, 6, 7, 10, 11, 14, 15,
	16, 17, 20, 21, 24, 25, 28, 29, 18, 19, 22, 23, 26, 27, 30, 31,
	32, 33, 36, 37, 40, 41, 44, 45, 34, 35, 38, 39, 42, 43, 46, 47,
	48, 49, 52, 53, 56, 57, 60, 61, 50, 51, 54, 55, 58, 59, 62, 63,
};

static const uint8_t decode8[32] = {
	1, 3, 5, 7, 0, 2, 4, 6, 9, 11, 13, 15, 8, 10, 12, 14,
	17, 19, 21, 23, 16, 18, 20, 22, 25, 27, 29, 31, 24, 26, 28, 30,
};

// The texture RAM's 32-row bands written since a GPU renderer last took them (bit page * 32 + band), and
// the page an upload writes.
static uint64_t texDirty;
static int dirtyPage;

// Rows ypos to ypos + height marked written, and the next band (a texture running past the sheet's right
// edge carries on into the next row).
static void markRows(int ypos, int height) {
	for (int y = ypos; y <= ypos + height; y += 32) {
		texDirty |= 1ull << (dirtyPage * 32 + ((y >> 5) & 31));
	}
	texDirty |= 1ull << (dirtyPage * 32 + (((ypos + height) >> 5) & 31));
}

// (A texture placed past the sheet's last row wraps to its first, where MAME writes past its end.)
static void write16(uint16_t* sheet, int xpos, int ypos, int width, int height, const struct TexSource* s, uint32_t* at) {
	markRows(ypos, height);
	for (int y = ypos; y < ypos + height; y += 8) {
		for (int x = xpos; x < xpos + width; x += 8) {
			uint32_t t = (uint32_t) (y * 2048 + x);
			int b = 0;
			for (int j = 0; j < 8; j++) {
				for (int i = 0; i < 8; i++) {
					sheet[t++ & (SHEET - 1)] = (uint16_t) src16(s, *at + decode16[b ^ 1]);
					b++;
				}
				t += 2048 - 8;
			}
			*at += 64;
		}
	}
}

static void write8(uint16_t* sheet, int xpos, int ypos, int width, int height, bool upper, bool lower,
		const struct TexSource* s, uint32_t* at) {
	markRows(ypos, height);
	for (int y = ypos; y < ypos + height; y += 8) {
		for (int x = xpos; x < xpos + width; x += 8) {
			uint32_t t = (uint32_t) (y * 2048 + x);
			int b = 0;
			for (int j = 0; j < 8; j++) {
				for (int i = 0; i < 8; i += 2) {
					uint32_t const d = src16(s, *at + decode8[b]);
					uint16_t* p = &sheet[t++ & (SHEET - 1)];
					if (upper) {
						*p = (uint16_t) ((*p & 0xff) | (d & 0xff00));
					}
					if (lower) {
						*p = (uint16_t) ((*p & 0xff00) | ((d >> 8) & 0xff));
					}
					p = &sheet[t++ & (SHEET - 1)];
					if (upper) {
						*p = (uint16_t) ((*p & 0xff) | ((d & 0xff) << 8));
					}
					if (lower) {
						*p = (uint16_t) ((*p & 0xff00) | (d & 0xff));
					}
					b++;
				}
				t += 2048 - 8;
			}
			*at += 32;
		}
	}
}

static const int mipCoords[9][2] = {
	{1024, 512}, {1536, 768}, {1792, 896}, {1920, 960}, {1984, 992},
	{2016, 1008}, {2032, 1016}, {2040, 1020}, {2044, 1022},
};
static const int mipDivider[9] = {2, 4, 8, 16, 32, 64, 128, 256, 512};

// The sheet's rectangles an upload writes, for the decoded textures it drops (invalidate)
static struct {
	int x, y, w, h;
} written[12];
static int writtenCount;

static void wrote(int x, int y, int w, int h) {
	if (writtenCount < (int) (sizeof(written) / sizeof(written[0]))) {
		written[writtenCount].x = x, written[writtenCount].y = y;
		written[writtenCount].w = w, written[writtenCount++].h = h;
	}
}

// A tile's texel order where a level is under 8 texels across or down (Supermodel's reading; MAME writes
// no level that small): the 8 by 8 tile's order, in tiles of tw by th, the texels in 2 by 2 squares, the
// squares along the row, two rows at a time (each square's top right first).
static inline uint32_t smallOrder(int tw, int row, int col) {
	return (uint32_t) ((row / 2) * (2 * tw) + (col / 2) * 4 + (row % 2) * 2 + (1 - col % 2));
}

static void writeSmall(uint16_t* sheet, int xpos, int ypos, int width, int height, bool bitdepth, bool upper,
		bool lower, const struct TexSource* s, uint32_t* at) {
	markRows(ypos, height);
	int const tw = width < 8 ? width : 8, th = height < 8 ? height : 8;
	for (int y = ypos; y < ypos + height; y += th) {
		for (int x = xpos; x < xpos + width; x += tw) {
			for (int j = 0; j < th; j++) {
				uint32_t t = (uint32_t) ((y + j) * 2048 + x);
				for (int i = 0; i < tw; i++, t++) {
					uint16_t* const p = &sheet[t & (SHEET - 1)];
					if (bitdepth) {
						*p = (uint16_t) src16(s, *at + smallOrder(tw, j, i));
						continue;
					}
					// (as write8: a row pair's rows swapped, and the pairs' texels, from a 16-bit word's halves)
					uint32_t const d = src16(s, *at + smallOrder(tw, j ^ 1, i ^ 1) / 2);
					uint32_t const b = (i & 1) ? d & 0xff : d >> 8;
					if (upper) {
						*p = (uint16_t) ((*p & 0xff) | (b << 8));
					}
					if (lower) {
						*p = (uint16_t) ((*p & 0xff00) | b);
					}
				}
			}
			*at += bitdepth ? (uint32_t) (tw * th) : (uint32_t) (tw * th / 2 > 1 ? tw * th / 2 : 1);
		}
	}
}

static void writeLevel(uint16_t* sheet, int x, int y, int w, int h, bool bitdepth, bool upper, bool lower,
		const struct TexSource* s, uint32_t* at) {
	wrote(x, y, w, h);
	if (w < 8 || h < 8) {
		writeSmall(sheet, x, y, w, h, bitdepth, upper, lower, s, at);
	} else if (bitdepth) {
		write16(sheet, x, y, w, h, s, at);
	} else {
		write8(sheet, x, y, w, h, upper, lower, s, at);
	}
}

// A texture's smaller levels, after it in the data, each half the last across and down, down to 2 texels
// in the smaller (Supermodel's reading; MAME stops at 8), at the mipmap areas' places (level k at
// mipCoords[k - 1] plus its place over mipDivider[k - 1]).
static void writeLevels(uint16_t* sheet, int w, int h, int xpos, int ypos, bool bitdepth, bool upper, bool lower,
		const struct TexSource* s, uint32_t* at) {
	for (int k = 1; w >= 4 && h >= 4 && k <= 9; k++) {
		w /= 2;
		h /= 2;
		writeLevel(sheet, mipCoords[k - 1][0] + xpos / mipDivider[k - 1], mipCoords[k - 1][1] + ypos / mipDivider[k - 1],
			w, h, bitdepth, upper, lower, s, at);
	}
}

static void invalidate(int page);

static bool drawnAsIs;  // nothing the last display list was drawn from has changed since (model3Real3dRender)

static void upload(struct M3Real3D* r, uint32_t header, const struct TexSource* s) {
	drawnAsIs = false;
	int const width = 32 << ((header >> 14) & 7), height = 32 << ((header >> 17) & 7);
	int const xpos = (int) (header & 0x3f) * 32, ypos = (int) ((header >> 7) & 0x1f) * 32;
	int const page = (header >> 20) & 1;
	bool const bitdepth = (header >> 23) & 1, upper = (header >> 22) & 1, lower = (header >> 21) & 1;
	uint16_t* const sheet = r->texture[page];
	uint32_t at = 0;
	dirtyPage = page;
	writtenCount = 0;
	switch (header >> 24) {
	case 0x00:  // with its mipmaps
		writeLevel(sheet, xpos, ypos, width, height, bitdepth, upper, lower, s, &at);
		writeLevels(sheet, width, height, xpos, ypos, bitdepth, upper, lower, s, &at);
		break;
	case 0x01:  // without
		writeLevel(sheet, xpos, ypos, width, height, bitdepth, upper, lower, s, &at);
		break;
	case 0x02:  // only its mipmaps
		writeLevels(sheet, width, height, xpos, ypos, bitdepth, upper, lower, s, &at);
		break;
	default:  // 0x80 (a gamma table?) and anything else: nothing
		return;
	}
	// its tiles marked with their smaller levels or without
	int const tx = xpos / 32, tw = width / 32;
	uint64_t const bits = tx + tw >= 64 ? ~0ull << tx : ((1ull << tw) - 1) << tx;
	for (int ty = ypos / 32; ty < ypos / 32 + height / 32 && ty < 32; ty++) {
		r->levels[page][ty] = (header >> 24) == 0x01 ? r->levels[page][ty] & ~bits : r->levels[page][ty] | bits;
	}
	invalidate(page);
}

// Whether a texture's smaller levels were written: by an upload with them or of them alone over every one
// of its tiles, and none since without them. A texture uploaded without its levels and never given them
// is drawn from itself alone, at every distance: a game's road, its levels' areas never written, otherwise
// read nothing there and went black in the distance.
static bool hasLevels(const struct M3Real3D* r, int page, int x, int y, int w, int h) {
	int const tw = 1 << w;
	uint64_t const bits = x + tw >= 64 ? ~0ull << x : ((1ull << tw) - 1) << x;
	for (int ty = y; ty < y + (1 << h) && ty < 32; ty++) {
		if ((r->levels[page][ty] & bits) != bits) {
			return false;
		}
	}
	return true;
}

// While the thread draws, textures from the video ROMs wait here, in order, to be uploaded once it has
// drawn (model3Real3dWait): at the latest before the next display list's own uploads, as they would be
// without the thread, since only the drawing reads the sheets.
static struct {
	struct M3Real3D* r;
	uint32_t address, header;
} vromQueue[4096];
static int vromQueued;
static bool drawingNow(void);

void model3Real3dVromTexture(struct M3Real3D* r, uint32_t address, uint32_t header) {
	drawnAsIs = false;
	if (drawingNow() && vromQueued < (int) (sizeof(vromQueue) / sizeof(vromQueue[0]))) {
		vromQueue[vromQueued].r = r;
		vromQueue[vromQueued].address = address;
		vromQueue[vromQueued++].header = header;
		return;
	}
	model3Real3dWait();
	struct TexSource const s = {NULL, 0, address};
	upload(r, header, &s);
}

// ---- Textures decoded (MAME's get_texture and its cache)
//
// A texture as MAME's cache has it, decoded to ARGB, by its sheet, place (in 32-texel units), size (as
// 32 << width) and format; its mirrored halves are worked out as it is read rather than stored. Its
// smaller levels come from the mipmap areas, down to 2 texels in the smaller of its sides (Supermodel's
// reading; MAME has no levels), each decoded once a triangle reaches it. An upload drops every decoded
// texture any decoded level of it overlaps: MAME drops only those that start in the tiles it covers.

enum { MAX_LEVEL = 9 };

struct Tex {
	uint32_t* level[MAX_LEVEL + 1];  // level 0 is the texture itself
	uint8_t page, x, y, width, height, format, levels;  // levels: the last level's number
	uint8_t decoded;  // the last level decoded (the rest only once a triangle reaches them: texturesFor)
	bool solid;  // a texel of those levels is wholly solid
	struct Tex* next;
};

static struct Tex* cache[2][32][64];

static void dropTex(struct Tex** link) {
	struct Tex* const t = *link;
	*link = t->next;
	free(t->level[0]);
	free(t);
}

// Level k of a texture at x, y (texels), size w by h: its rectangle in the sheet
static inline void levelRect(int k, int x, int y, int w, int h, int* rx, int* ry, int* rw, int* rh) {
	*rx = k ? mipCoords[k - 1][0] + x / mipDivider[k - 1] : x;
	*ry = k ? mipCoords[k - 1][1] + y / mipDivider[k - 1] : y;
	*rw = w >> k;
	*rh = h >> k;
}

static bool overlapsWritten(int x, int y, int w, int h) {
	for (int i = 0; i < writtenCount; i++) {
		if (x < written[i].x + written[i].w && x + w > written[i].x && y < written[i].y + written[i].h &&
				y + h > written[i].y) {
			return true;
		}
	}
	return false;
}

static void invalidate(int page) {
	// (every level past the first is in the sheet's mipmap areas, its bottom right quarter)
	bool const mips = overlapsWritten(1024, 512, 1024, 512);
	for (int ty = 0; ty < 32; ty++) {
		for (int tx = 0; tx < 64; tx++) {
			struct Tex** link = &cache[page][ty][tx];
			while (*link) {
				struct Tex const* t = *link;
				bool hit = false;
				for (int k = 0; k <= (mips ? t->decoded : 0) && !hit; k++) {
					int x, y, w, h;
					levelRect(k, t->x * 32, t->y * 32, 32 << t->width, 32 << t->height, &x, &y, &w, &h);
					hit = overlapsWritten(x, y, w, h);
				}
				if (hit) {
					dropTex(link);
				} else {
					link = &(*link)->next;
				}
			}
		}
	}
}

void model3Real3dLoaded(void) {
	model3Real3dWait();
	drawnAsIs = false;
	texDirty = ~0ull;  // (a GPU renderer takes the whole texture RAM again)
	for (int p = 0; p < 2; p++) {
		for (int ty = 0; ty < 32; ty++) {
			for (int tx = 0; tx < 64; tx++) {
				while (cache[p][ty][tx]) {
					dropTex(&cache[p][ty][tx]);
				}
			}
		}
	}
}

// (format 0 to 7, or 8 to 11 as below; 16 more: its colors turned over, header word 6's bits 24-30 being 2,
// Supermodel's reading)
static uint32_t texel(uint32_t t, int format) {
	if (format & 16) {
		return texel(t, format & 15) ^ 0xffffff;
	}
	switch (format) {
	case 0: return argb(pal1(~t >> 15), pal5(t >> 10), pal5(t >> 5), pal5(t));    // 1-5-5-5
	case 1: return argb(pal4(t >> 4), pal4(t), pal4(t), pal4(t));                   // A4L4, low byte
	case 2: return argb(pal4(t), pal4(t >> 4), pal4(t >> 4), pal4(t >> 4));         // L4A4, low byte (MAME: A4L4?)
	case 3: return argb(pal4(t >> 12), pal4(t >> 8), pal4(t >> 8), pal4(t >> 8));   // A4L4, high byte
	case 4: return argb(pal4(t >> 8), pal4(t >> 12), pal4(t >> 12), pal4(t >> 12)); // L4A4, high byte
	case 5: return argb((t & 0xff) != 0xff ? 0xff : 0, t & 0xff, t & 0xff, t & 0xff);  // L8, low byte: white is clear
	case 6: return argb((t >> 8) != 0xff ? 0xff : 0, t >> 8, t >> 8, t >> 8);          // L8, high byte
	// 1 to 4 on a cut out polygon (contour): the grey nibble alone, with white clear (Supermodel's reading)
	case 8: return argb((t & 15) != 15 ? 0xff : 0, pal4(t), pal4(t), pal4(t));
	case 9: return argb((t >> 4 & 15) != 15 ? 0xff : 0, pal4(t >> 4), pal4(t >> 4), pal4(t >> 4));
	case 10: return argb((t >> 8 & 15) != 15 ? 0xff : 0, pal4(t >> 8), pal4(t >> 8), pal4(t >> 8));
	case 11: return argb((t >> 12) != 15 ? 0xff : 0, pal4(t >> 12), pal4(t >> 12), pal4(t >> 12));
	default: return argb(pal4(t), pal4(t >> 12), pal4(t >> 8), pal4(t >> 4));       // 4-4-4-4
	}
}

// Its levels decoded up to level k (wrapping in each level's area, as Supermodel's)
static void decodeLevels(const struct M3Real3D* r, struct Tex* t, int k) {
	k = k < t->levels ? k : t->levels;
	int const pw = 32 << t->width, ph = 32 << t->height;
	const uint16_t* const sheet = r->texture[t->page];
	for (int l = t->decoded + 1; l <= k; l++) {
		int const lw = pw >> l, lh = ph >> l, ax = mipCoords[l - 1][0], ay = mipCoords[l - 1][1];
		int const mx = 2047 >> l, my = 1023 >> l, bx = (t->x * 32) >> l, by = (t->y * 32) >> l;
		uint32_t* at = t->level[l] = t->level[l - 1] + (pw >> (l - 1)) * (ph >> (l - 1));
		for (int ty = 0; ty < lh; ty++) {
			const uint16_t* const row = sheet + (ay + ((by + ty) & my)) * 2048;
			for (int tx = 0; tx < lw; tx++) {
				uint32_t const c = texel(row[ax + ((bx + tx) & mx)], t->format);
				t->solid |= c >= 0xff000000;
				*at++ = c;
			}
		}
		t->decoded = (uint8_t) l;
	}
}

// The texture decoded, with its levels to level k at least
static const struct Tex* getTexture(const struct M3Real3D* r, int page, int x, int y, int width, int height, int format,
		int k) {
	for (struct Tex* t = cache[page][y][x]; t; t = t->next) {
		if (t->width == width && t->height == height && t->format == format) {
			if (k > t->decoded) {
				decodeLevels(r, t, k);
			}
			return t;
		}
	}
	int const pw = 32 << width, ph = 32 << height;
	// its levels: down to 2 texels in the smaller side (log2 of it, less 1)
	int const levels = (width < height ? width : height) + 4;
	size_t total = 0;
	for (int l = 0; l <= levels; l++) {
		total += (size_t) (pw >> l) * (size_t) (ph >> l);
	}
	struct Tex* const t = malloc(sizeof(*t));
	uint32_t* const data = malloc(sizeof(uint32_t) * total);
	if (!t || !data) {
		free(t);
		free(data);
		return NULL;
	}
	*t = (struct Tex) {{data}, (uint8_t) page, (uint8_t) x, (uint8_t) y, (uint8_t) width, (uint8_t) height,
		(uint8_t) format, (uint8_t) levels, 0, false, cache[page][y][x]};
	cache[page][y][x] = t;
	const uint16_t* const sheet = r->texture[page];
	for (int ty = 0; ty < ph; ty++) {
		uint32_t const row = (uint32_t) ((y * 32 + ty) * 2048 + x * 32);
		for (int tx = 0; tx < pw; tx++) {
			uint32_t const c = texel(sheet[(row + (uint32_t) tx) & (SHEET - 1)], format);  // (wrapping as written)
			t->solid |= c >= 0xff000000;
			data[ty * pw + tx] = c;
		}
	}
	decodeLevels(r, t, k);
	return t;
}

// A texel of level k of the texture with its mirrored halves (2 * pw by 2 * ph), as MAME stores it.
static inline uint32_t fetchLevel(const struct Tex* t, int k, uint32_t u, uint32_t v) {
	uint32_t const pw = (32u << t->width) >> k, ph = (32u << t->height) >> k;
	if (u >= pw) {
		u = 2 * pw - 1 - u;
	}
	if (v >= ph) {
		v = 2 * ph - 1 - v;
	}
	return t->level[k][v * pw + u];
}

// ---- Matrices (MAME's, row vectors on the left)

typedef float Matrix[4][4];

static void multiply(const Matrix a, const Matrix b, Matrix out) {
	Matrix tmp;
	for (int i = 0; i < 4; i++) {
		for (int j = 0; j < 4; j++) {
			tmp[i][j] = (a[i][0] * b[0][j]) + (a[i][1] * b[1][j]) + (a[i][2] * b[2][j]) + (a[i][3] * b[3][j]);
		}
	}
	memcpy(out, tmp, sizeof(tmp));
}

typedef float Four __attribute__((vector_size(16)));

// A place (its fourth coordinate 1) through a matrix's rows
static inline Four placeThrough(const Four m[4], float x, float y, float z) {
	return (x * m[0]) + (y * m[1]) + (z * m[2]) + m[3];
}

// ---- The walk's state (none of it kept between frames)

// A vertex for clipping (poly.h's frustum_clip_vertex<float, 4>): x, y, z, w, then u, v, intensity and,
// for a highlight, how squarely it faces the sun (the cosine, -1 to 1).
struct ClipVertex {
	float x, y, z, w;
	float p[4];
};

// A triangle's sides: how far one is from (x, y) along its axis is at + x * perX + y * perY (a side that isn't its
// polygon's, or has no length: too far to count); steep's bit is set for one whose axis is x
struct Sides {
	float at[3], perX[3], perY[3];
	uint8_t steep;
};

struct Tri {
	struct ClipVertex v[3];
	uint32_t texture;  // its place, size, format and sheet, as M3_TEX_ bits (model3real3d.h)
	uint32_t param;
	int transparency;
	uint32_t color;
	// its fog (Supermodel's reading; MAME draws none): fogI times the start plus density times the
	// pixel's w, held to 0 to 1, of fogColor in place of the pixel's own
	float fogStart, fogDensity, fogI;
	uint32_t fogColor;
	int port;  // its viewport in w.ports (-1: past them)
	const struct Tex* tex;  // its texture decoded, before the drawing (texturesFor)
	float lodK;  // its texture's level at a pixel: lodK less the bits of the pixel's 1/w over 2^22 (lodFor)
	// its highlight (Supermodel's reading; MAME draws none): the shape (0: none, 1 to 4: a smooth polygon's,
	// its cosine to the 8th, 16th, 32nd or 64th; 5: a flat one's, the same all over) and its brightness
	int shine;
	float shineK;
	// its detail texture, up close (Supermodel's reading; MAME draws none): 0 for none, else 8 plus header
	// word 2's bits 5-7, which of the other sheet's eight, and bits 2-3 over 16; its level as lodK; decoded
	uint32_t micro;
	float microK;
	const struct Tex* microTex;
	// its order among its viewport priority's (Supermodel's reading; MAME has neither): bit 1, over all the
	// others, whatever their depth; bit 0, layered: on the surface it lies on, after the rest; and what its w
	// is taken times for its depth (a layered one's, a little nearer)
	int order;
	float depth;
	bool clear;  // translucent: drawn on half of a checkerboard, and which
	uint8_t half;
	uint8_t edges;  // which of its sides are its polygon's: bit 0 v[0] to v[1], 1 v[1] to v[2], 2 v[2] to v[0]
	uint8_t sided;  // whether its sidesFor is worked out: when the first of its pixels needs it
	int32_t top, bottom;  // its first row and the one past its last, unclipped, likewise (texturesFor)
};

// What a viewport gives its models.
struct View {
	int pri;
	Matrix projection, coordinateSystem;
	float viewportX, viewportY, viewportWidth, viewportHeight, viewportNear, viewportFar;
	float cota;  // the viewport's word 3, which a texture's level of detail is taken by
	float light[3], lightIntensity, ambient;
	// Its fog: its color times its fog ambient, start and density.
	uint32_t fogColor;
	float fogStart, fogDensity;
	int port;  // its place in ports
};

static struct {
	const struct M3Real3D* r;
	// the memory the walk reads: the Real3D's own, or the drawing thread's copy of it (model3Real3dThread)
	const uint32_t *displayList, *culling, *polygon;
	Matrix stack[MATRIX_STACK];
	int stackPtr;
	struct View view;
	uint32_t matrixBase;
	int listDepth;
	uint32_t nodes;  // culling nodes walked this frame
	// The texture offset a Step 1.5+ culling node gives its models and its children's (Supermodel's
	// reading; MAME has none): added to a polygon's texture place, in 32 texels, wrapping in the sheet,
	// and a flip of its sheet.
	int texOffX, texOffY, texPage;
	// The level-of-detail table (the viewport's word 23) and what a Step 1.5+ culling node passes to its
	// children: its model scale (sizing the radii), culling turned off, and the alpha its level of detail
	// fades it to (Supermodel's reading; MAME draws every node whole, at its first level).
	uint32_t lodTable;
	float modelScale, modelAlpha;
	bool noCulling;
	int triCount;
	// where each pass's start, and after them the ends: a priority's own, then its over-all ones (order bit 1)
	int triIndex[MODEL3_PASSES + 1];
	int priorityTris[4];  // each priority's triangles, and whether some have an order
	bool ordered[4];
	// Every viewport drawn this frame, for the fog layer (fillFor)
	struct Port {
		int pri, x, y, width, height;
		uint32_t fogColor;  // (its own, before its fog ambient)
		uint8_t scrollFog, scrollAtt, fogAtt, fogAmbient;
		float fogStart, fogDensity;
		// Its spotlight (Supermodel's reading; MAME has none): an ellipse on the screen, its centre and
		// the pixels to its edge; from a w, start, full to start plus extent and fading past it; its color
		// (red, green and blue bits, 4 2 1) added to a lit polygon's light; and its color on the fog, times
		// the fog color and its attenuation
		float spotX, spotY, spotW, spotH, spotStart, spotExtent;
		float zPerW;  // (a pixel's w to its distance)
		uint32_t spotColor, spotFog;
		bool spot;  // any of it
	} ports[64];
	int portCount;
} w;

static struct Tri tris[TRI_BUFFER];
// The picture's triangles in their order, as places in tris (triIndex counts in it)
static uint16_t order[TRI_BUFFER];
static float zb[FB_W * FB_H];
// Which triangle is nearest at each pixel, of those that wait to be drawn until all are known (drawRows): 1 plus
// its place in tris, 0 for a pixel already drawn or empty
static uint16_t nearest[FB_W * FB_H];

// MAME's get_memory_pointer, word by word: the display list's RAM (from 0x800000) or the culling RAM.
// (Past either: 0, where MAME stops with an error or reads past them.)
static inline uint32_t mem(uint32_t address) {
	if (address & 0x800000) {
		uint32_t const i = address & 0x7fffff;
		return i < 0x100000 / 4 ? w.displayList[i] : 0;
	}
	return address < 0x400000 / 4 ? w.culling[address] : 0;
}

static inline float memf(uint32_t address) {
	return u2f(mem(address));
}

static void loadMatrix(int n, Matrix out) {
	uint32_t const a = w.matrixBase + (uint32_t) n * 12;
	float m[12];
	for (int i = 0; i < 12; i++) {
		m[i] = memf(a + (uint32_t) i);
	}
	out[0][0] = m[3]; out[0][1] = m[6]; out[0][2] = m[9]; out[0][3] = 0.0f;
	out[1][0] = m[4]; out[1][1] = m[7]; out[1][2] = m[10]; out[1][3] = 0.0f;
	out[2][0] = m[5]; out[2][1] = m[8]; out[2][2] = m[11]; out[2][3] = 0.0f;
	out[3][0] = m[0]; out[3][1] = m[1]; out[3][2] = m[2]; out[3][3] = 1.0f;
}

static void setProjection(float left, float right, float top, float bottom, float near, float far) {
	float const l = near * tanf(left * 0.5f), r = near * tanf(right * 0.5f);
	float const t = near * tanf(top * 0.5f), b = near * tanf(bottom * 0.5f);
	Matrix* const p = &w.view.projection;
	(*p)[0][0] = (2.0f * near) / (l - r);
	(*p)[0][1] = 0.0f;
	(*p)[0][2] = (r + l) / (r - l);
	(*p)[0][3] = 0.0f;
	(*p)[1][0] = 0.0f;
	(*p)[1][1] = (2.0f * near) / (t - b);
	(*p)[1][2] = (t + b) / (t - b);
	(*p)[1][3] = 0.0f;
	(*p)[2][0] = 0.0f;
	(*p)[2][1] = 0.0f;
	(*p)[2][2] = -(far + near) / (far - near);
	(*p)[2][3] = -(2.0f * far * near) / (far - near);
	(*p)[3][0] = 0.0f;
	(*p)[3][1] = 0.0f;
	(*p)[3][2] = -1.0f;
	(*p)[3][3] = 0.0f;
}

// ---- Clipping (poly.h's frustum_clip_w, frustum_clip and frustum_clip_all)

static inline void lerpVertex(struct ClipVertex* o, const struct ClipVertex* a, const struct ClipVertex* b, float t) {
	o->x = a->x + ((b->x - a->x) * t);
	o->y = a->y + ((b->y - a->y) * t);
	o->z = a->z + ((b->z - a->z) * t);
	o->w = a->w + ((b->w - a->w) * t);
	for (int i = 0; i < 4; i++) {
		o->p[i] = a->p[i] + ((b->p[i] - a->p[i]) * t);
	}
}

static int clipW(struct ClipVertex* v, int n) {
	if (n <= 0) {
		return 0;
	}
	float const W_PLANE = 0.000001f;
	struct ClipVertex out[16];
	int count = 0, prev = n - 1;
	for (int i = 0; i < n; i++) {
		int const side1 = v[i].w < W_PLANE ? -1 : 1, side2 = v[prev].w < W_PLANE ? -1 : 1;
		if (side1 * side2 < 0) {
			float const wdiv = v[prev].w - v[i].w;
			if (wdiv == 0.0f) {
				return 0;
			}
			lerpVertex(&out[count++], &v[prev], &v[i], fabsf((W_PLANE - v[prev].w) / wdiv));
		}
		if (side1 > 0) {
			out[count++] = v[i];
		}
		prev = i;
	}
	memcpy(v, out, sizeof(out[0]) * (size_t) count);
	return count;
}

static inline float axisOf(const struct ClipVertex* v, int axis) {
	return axis == 0 ? v->x : axis == 1 ? v->y : v->z;
}

static int clipAxis(struct ClipVertex* v, int n, int axis, int sign) {
	if (n <= 0) {
		return 0;
	}
	struct ClipVertex out[16];
	int count = 0, prev = n - 1;
	for (int i = 0; i < n; i++) {
		float a1 = axisOf(&v[i], axis), a2 = axisOf(&v[prev], axis);
		if (!sign) {
			a1 = -a1;
			a2 = -a2;
		}
		int const side1 = a1 <= v[i].w ? 1 : -1, side2 = a2 <= v[prev].w ? 1 : -1;
		if (side1 * side2 < 0) {
			float const wdiv = (v[prev].w - a2) - (v[i].w - a1);
			if (wdiv == 0.0f) {
				return 0;
			}
			lerpVertex(&out[count++], &v[prev], &v[i], fabsf((v[prev].w - a2) / wdiv));
		}
		if (side1 > 0) {
			out[count++] = v[i];
		}
		prev = i;
	}
	memcpy(v, out, sizeof(out[0]) * (size_t) count);
	return count;
}

// Whether clipAll is sure to leave nothing of a polygon: every corner in front of the near plane (the
// first clipped, so exactly), or outside one side by a margin (1/10000 of its size) that the earlier
// sides' clipping can't carry a corner back over by rounding (each new corner lies between two others,
// off by a few units in the last place). NaNs are never outside.
static bool surelyClipped(const struct ClipVertex* v, int n) {
	bool behind = true;
	for (int i = 0; i < n; i++) {
		behind = behind && v[i].w < 0.000001f;
	}
	if (behind) {
		return true;
	}
	for (int axis = 0; axis < 3; axis++) {
		for (int sign = 0; sign < 2; sign++) {
			bool out = true;
			for (int i = 0; i < n && out; i++) {
				float const a = sign ? axisOf(&v[i], axis) : -axisOf(&v[i], axis);
				out = a - v[i].w > 0.0001f * (fabsf(a) + fabsf(v[i].w));
			}
			if (out) {
				return true;
			}
		}
	}
	return false;
}

// Whether clipAll would leave a polygon as it is: every corner inside every plane, as it compares them (a NaN
// is not)
static bool wholeInside(const struct ClipVertex* v, int n) {
	bool in = true;
	for (int i = 0; i < n; i++) {
		float const w = v[i].w;
		in &= (w >= 0.000001f) & (v[i].x <= w) & (-v[i].x <= w) & (v[i].y <= w) & (-v[i].y <= w) & (v[i].z <= w) &
			(-v[i].z <= w);
	}
	return in;
}

// Whether a side lies along the viewport's border, where the clipping cut the polygon
static bool onBorder(const struct View* view, const struct ClipVertex* a, const struct ClipVertex* b) {
	float const x0 = view->viewportX, x1 = x0 + view->viewportWidth, y0 = view->viewportY, y1 = y0 + view->viewportHeight;
#define ALONG(m, at) (fabsf(a->m - (at)) < 0.01f && fabsf(b->m - (at)) < 0.01f)
	return ALONG(x, x0) || ALONG(x, x1) || ALONG(y, y0) || ALONG(y, y1);
#undef ALONG
}

static int clipAll(struct ClipVertex* v, int n) {
	n = clipW(v, n);
	for (int axis = 0; axis < 3; axis++) {
		n = clipAxis(v, n, axis, 0);
		n = clipAxis(v, n, axis, 1);
	}
	return n;
}

// ---- Models (MAME's draw_model)

// A model's words: from the video ROMs, or (below their first 4 MB, which it overlays) the polygon RAM,
// by where the model starts. (A model running on past the polygon RAM's end reads 0 there.)
static inline uint32_t modelWord(bool vrom, uint32_t a) {
	return vrom ? vromWord(a) : a < 0x100000 ? w.polygon[a] : 0;
}

struct Vertex {
	float x, y, z, u, v, nx, ny, nz;
	float shade;  // a fixed-shaded polygon's light at the vertex (the x word's low byte)
};

static bool sunBelow;  // the sun's light can go below 0 (model3Real3dRender)
static atomic_bool givenUp;  // the list being drawn is to be dropped, another in its place (model3Real3dRender)

static inline bool dropped(void) {
	return atomic_load_explicit(&givenUp, memory_order_relaxed);
}

// Where a model's triangles go: tris from a thread's own block of it, a new one taken as it fills, and their places
// there in a list of the thread's.
enum { TRI_BLOCK = 64 };
static atomic_int trisTaken;
struct Sink {
	uint16_t* list;
	int count, next, end;
	bool ordered;  // some have an order
};

static struct Tri* pushTri(struct Sink* to) {
	if (to->next == to->end) {
		int const at = atomic_fetch_add_explicit(&trisTaken, TRI_BLOCK, memory_order_relaxed);
		if (at + TRI_BLOCK > TRI_BUFFER) {
			return NULL;
		}
		to->next = at;
		to->end = at + TRI_BLOCK;
	}
	to->list[to->count++] = (uint16_t) to->next;
	return &tris[to->next++];
}

// A model as the walk meets it, for drawModel: its place, what its nodes give it, and its box (NULL: none)
struct ModelBounds;
struct Model {
	uint32_t addr;
	const struct ModelBounds* box;
	Matrix matrix;
	float scale, alpha;
	int texOffX, texOffY, texPage;
};

// Puts count triangles in their order (struct Tri's), as they came within each but the layered ones last
// first, as the first of several on a pixel stays; how many come before the over-all ones. Without memory
// they stay as they are.
static int inOrder(uint16_t* t, int count) {
	uint16_t* const from = count > 0 ? malloc(sizeof(*from) * (size_t) count) : NULL;
	if (!from) {
		return count;
	}
	memcpy(from, t, sizeof(*from) * (size_t) count);
	int at = 0, over = 0;
	for (int k = 0; k < 4; k++) {
		over = k == 2 ? at : over;
		bool const back = (k & 1) != 0;
		for (int i = 0; i < count; i++) {
			uint16_t const f = from[back ? count - 1 - i : i];
			if (tris[f].order == k) {
				t[at++] = f;
			}
		}
	}
	free(from);
	return over;
}

// The light's term for a normal: the normal through the model's transform (a row times it, as the
// vertices go; MAME takes the transform turned over), dotted with the sun. Over the model's own scale, which
// the transform has in it, and held to -1 to 1 (Supermodel's reading: some games enlarge a model without
// giving its scale).
static inline float lightDot(const struct View* view, float perScale, float nx, float ny, float nz, Matrix transform) {
	float nv[3];
	for (int j = 0; j < 3; j++) {
		nv[j] = (nx * transform[0][j]) + (ny * transform[1][j]) + (nz * transform[2][j]);
	}
	float const d = ((nv[0] * view->light[0]) + (nv[1] * view->light[1]) + (nv[2] * view->light[2])) * perScale;
	return d < 1.0f ? (d > -1.0f ? d : -1.0f) : d >= 1.0f ? 1.0f : d;  // (a NaN stays)
}

// A vertex's normal from its signed bytes (each over 127), and a fixed-shaded one's light (twice it plus
// 1, over 255): worked out once, at power-on, for every byte.
static float normal[256], shade[256];

// ---- Video ROM models that surely clip whole
//
// A video ROM model's box: the least and most of its vertices' fixed-point x, y and z, found once by
// walking it as drawModel does (the video ROMs don't change). Where all eight corners of the box, through
// the model's transform, are behind the eye, or all outside one plane of the view with room to spare for
// the rounding of a vertex's own transform, every vertex is, so surelyClipped holds for every polygon and
// the model draws nothing: then it isn't walked.
enum { BOUNDS_SLOTS = 1 << 14, BOUNDS_PROBES = 16, BOUNDS_POLYGONS = 65536 };
static struct ModelBounds {
	uint32_t addr;
	uint8_t state;  // 0 an empty slot, 1 the box found, 2 none (no vertices, or too long a model)
	int32_t lo[3], hi[3];
} bounds[BOUNDS_SLOTS];

static void boundsWalk(uint32_t addr, struct ModelBounds* b) {
	uint32_t index = addr;
	bool first = true, last = false, any = false;
	unsigned written = 0;  // the vertex slots a polygon has filled (one sharing any other is no)
	for (int i = 0; i < 3; i++) {
		b->lo[i] = INT32_MAX;
		b->hi[i] = INT32_MIN;
	}
	b->state = 2;
	for (int count = 0; !last; count++) {
		if (count == BOUNDS_POLYGONS) {
			return;
		}
		uint32_t header[7];
		for (int i = 0; i < 7; i++) {
			header[i] = vromWord(index++);
		}
		if ((first && (header[0] & 0x0f) != 0) || header[6] == 0 || (header[0] & 0x300) == 0x300) {
			break;
		}
		first = false;
		last = (header[1] & 0x4) != 0;
		int const n = (header[0] & 0x40) ? 4 : 3;
		if (header[0] & 0xf & ~written) {
			return;
		}
		int vi = 0;
		for (int v = 0; v < 4; v++) {
			vi += (header[0] >> v) & 1;
		}
		written |= (1u << (vi > n ? vi : n)) - 1;
		for (; vi < n; vi++) {
			for (int i = 0; i < 3; i++) {
				int32_t const c = (int32_t) vromWord(index++) >> 8;
				b->lo[i] = c < b->lo[i] ? c : b->lo[i];
				b->hi[i] = c > b->hi[i] ? c : b->hi[i];
			}
			index++;  // (its texture's u and v)
			any = true;
		}
		if ((header[6] & 0x400) && (((header[3] >> 3) & 7) >= 6 || (header[3] & 7) >= 6)) {
			break;
		}
	}
	b->state = any ? 1 : 2;
}

static const struct ModelBounds* boundsOf(uint32_t addr) {
	uint32_t h = (addr * 0x9e3779b1u) >> 18;
	for (int i = 0; i < BOUNDS_PROBES; i++, h = (h + 1) & (BOUNDS_SLOTS - 1)) {
		struct ModelBounds* const b = &bounds[h];
		if (b->state && b->addr == addr) {
			return b->state == 1 ? b : NULL;
		}
		if (!b->state) {
			b->addr = addr;
			boundsWalk(addr, b);
			return b->state == 1 ? b : NULL;
		}
	}
	return NULL;
}

// Whether every vertex in the box, through vp as placeThrough has it, is sure to pass surelyClipped:
// each corner's terms worked out in double, with each of its clip coordinates given room for a float
// transform's rounding (1/100000 of the sum of its terms' sizes, many times the most a vertex's can be off),
// and surelyClipped's margin taken a little wider. (A corner far enough out for a float to overflow is no.)
static bool modelSurelyClipped(const struct ModelBounds* b, const Matrix vp, float fraction) {
	double val[8][4], size[8][4];
	for (int c = 0; c < 8; c++) {
		double const pos[3] = {(double) ((c & 1) ? b->hi[0] : b->lo[0]) * fraction,
			(double) ((c & 2) ? b->hi[1] : b->lo[1]) * fraction, (double) ((c & 4) ? b->hi[2] : b->lo[2]) * fraction};
		for (int j = 0; j < 4; j++) {
			double v = vp[3][j], z = fabs((double) vp[3][j]);
			for (int k = 0; k < 3; k++) {
				v += pos[k] * vp[k][j];
				z += fabs(pos[k] * vp[k][j]);
			}
			if (!(z < 1e30)) {
				return false;
			}
			val[c][j] = v;
			size[c][j] = z;
		}
	}
	bool behind = true;
	for (int c = 0; c < 8 && behind; c++) {
		behind = val[c][3] + 1e-5 * size[c][3] < 0.999 * (double) 0.000001f;
	}
	if (behind) {
		return true;
	}
	for (int axis = 0; axis < 3; axis++) {
		for (int sign = 0; sign < 2; sign++) {
			bool out = true;
			for (int c = 0; c < 8 && out; c++) {
				double const a = sign ? val[c][axis] : -val[c][axis], w = val[c][3];
				double const room = 1e-5 * (size[c][axis] + size[c][3]);
				out = a - w > 1.001e-4 * (fabs(a) + fabs(w) + room) + room;
			}
			if (out) {
				return true;
			}
		}
	}
	return false;
}

static inline float wPerZ(const struct View* view);

// A textured polygon's level of detail, as Supermodel has the Real3D take it: at a pixel, log2 of the
// square of its distance over the base, the polygon's distance from the eye along its normal (its face
// normal turned into view space, by any vertex's place, the same at every one of a flat polygon's) times
// the viewport's word 3 times the texture's density, header word 5's top 24 bits (12.12 fixed point on
// Step 1.0, 10.14 on the others). As lodK, for a pixel's level from the bits of its 1/w (as a float,
// over 2^23 less 127, near enough its log2): 254 less log2 of the base, times the square of this
// renderer's w over the distance. A base of 0 is the smallest level; a back face's, as its front's.
static float lodFor(const struct View* view, uint32_t header5, const float* face, const struct Vertex* vertex, int n, const Matrix m) {
	float const np = (float) (header5 >> 8) * (step < 0x15 ? 1.0f / 4096.0f : 1.0f / 16384.0f);
	float nv[3];
	for (int j = 0; j < 3; j++) {
		nv[j] = (face[0] * m[0][j]) + (face[1] * m[1][j]) + (face[2] * m[2][j]);
	}
	float d = 0.0f;
	for (int i = 0; i < n; i++) {
		for (int j = 0; j < 3; j++) {
			d += ((vertex[i].x * m[0][j]) + (vertex[i].y * m[1][j]) + (vertex[i].z * m[2][j]) + m[3][j]) * nv[j];
		}
	}
	float const k = wPerZ(view);
	float const base = fabsf((d / (float) n) * view->cota * np) * k * k;
	if (base == 0.0f) {
		return 1e30f;
	}
	return base < INFINITY ? 254.0f - log2f(base) : -1e30f;  // (a NaN or infinite base: the texture itself)
}

// Whether a polygon's own normal points away from the eye, over all its vertices (the eye is at 0, so
// a vertex's place is the way to it).
static bool facesAway(const float face[3], const struct Vertex* v, int n, const Matrix m) {
	float d = 0.0f;
	for (int j = 0; j < 3; j++) {
		float p = 0.0f;
		for (int i = 0; i < n; i++) {
			p += (v[i].x * m[0][j]) + (v[i].y * m[1][j]) + (v[i].z * m[2][j]) + m[3][j];
		}
		d += p * ((face[0] * m[0][j]) + (face[1] * m[1][j]) + (face[2] * m[2][j]));
	}
	return d > 0.0f;
}

// A model's triangles into to. It reads nothing the walk changes, so models can be made on several threads.
static void drawModel(const struct Model* model, const struct View* view, struct Sink* to) {
	uint32_t const addr = model->addr;
	uint32_t index = addr;
	bool const vrom = addr >= 0x100000;
	float const size = fabsf(model->scale);
	float const perScale = size > 0.0f && size < INFINITY ? 1.0f / size : 1.0f;
	bool last = false, first = true;
	struct Vertex vertex[4], prev[4];
	struct ClipVertex clip[16];
	Matrix transform, vp, coord;
	memset(coord, 0, sizeof(coord));
	coord[0][0] = view->coordinateSystem[0][1];
	coord[1][1] = view->coordinateSystem[1][2];
	coord[2][2] = -view->coordinateSystem[2][0];
	coord[3][3] = 1.0f;
	// positions: 17.7 fixed point on Step 1.0, 13.11 on the others
	float const fraction = step < 0x15 ? 1.0f / 128.0f : 1.0f / 2048.0f;
	memcpy(transform, model->matrix, sizeof(transform));
	multiply(transform, coord, transform);
	multiply(transform, view->projection, vp);
	if (model->box && modelSurelyClipped(model->box, vp, fraction)) {
		return;
	}
	memset(prev, 0, sizeof(prev));
	Four rows[4];
	memcpy(rows, vp, sizeof(rows));

	while (!last) {
		uint32_t header[7];
		for (int i = 0; i < 7; i++) {
			header[i] = modelWord(vrom, index++);
		}
		if (first && (header[0] & 0x0f) != 0) {
			return;
		}
		first = false;
		if (header[6] == 0) {
			return;
		}
		if (header[1] & 0x4) {
			last = true;
		}
		if ((header[0] & 0x300) == 0x300) {
			return;
		}
		int n = (header[0] & 0x40) ? 4 : 3;
		float const uvScale = (header[1] & 0x40) ? 1.0f : (1.0f / 8.0f);  // 16.0 or 13.3
		// The light's normal, as Supermodel has it from the hardware (MAME takes every polygon's from its
		// vertices): a smooth-shaded polygon's (header[1] bit 3) is its vertices', the low bytes of their
		// x, y and z; any other's is its own, header[1] to [3] (2.22 fixed point), at every vertex. A
		// fixed-shaded one that isn't smooth (bit 5) has no normal: its vertices carry the light itself
		// (the sun's term, -1 to 1, signed as the Real3D starts; a render setting through its JTAG port
		// makes it 0 to 1, not followed here).
		bool const smooth = (header[1] & 0x8) != 0, fixedShade = !smooth && (header[1] & 0x20) != 0;
		float const face[3] = {(float) ((int32_t) header[1] >> 8) / 4194304.0f,
			(float) ((int32_t) header[2] >> 8) / 4194304.0f,
			(float) ((int32_t) header[3] >> 8) / 4194304.0f};
		int vi = 0;
		for (int v = 0; v < 4; v++) {
			if (header[0] & (1u << v)) {
				vertex[vi++] = prev[v];
			}
		}
		for (; vi < n; vi++) {
			uint32_t const xw = modelWord(vrom, index++), yw = modelWord(vrom, index++);
			uint32_t const zw = modelWord(vrom, index++), uv = modelWord(vrom, index++);
			vertex[vi].x = (float) ((int32_t) xw >> 8) * fraction;
			vertex[vi].y = (float) ((int32_t) yw >> 8) * fraction;
			vertex[vi].z = (float) ((int32_t) zw >> 8) * fraction;
			vertex[vi].u = (float) (uint16_t) (uv >> 16);
			vertex[vi].v = (float) (uint16_t) uv;
			vertex[vi].nx = normal[(uint8_t) xw];
			vertex[vi].ny = normal[(uint8_t) yw];
			vertex[vi].nz = normal[(uint8_t) zw];
			// (unsigned on a polygon with a highlight: Supermodel's reading)
			vertex[vi].shade = (header[0] & 0x80) ? (float) (uint8_t) xw / 255.0f : shade[(uint8_t) xw];
		}
		memcpy(prev, vertex, sizeof(prev));

		uint32_t color = (header[1] & 0x2) ? (header[4] >> 8) & 0xffffff
			: w.polygon[0x400 + ((header[4] >> 8) & 0x7ff)];
		if (header[4] & 0x80) {
			// The translator map (Supermodel's reading; MAME has none): the colour times 16, so a
			// textured polygon colored 101010 is drawn at the texture's own colors, not near black.
			uint32_t c = 0;
			for (int k = 0; k < 24; k += 8) {
				uint32_t const ch = ((color >> k) & 0xff) * 16;
				c |= (ch > 0xff ? 0xff : ch) << k;
			}
			color = c;
		}
		int transparency = (header[6] & 0x800000) ? 32 : (int) ((header[6] >> 18) & 0x1f);
		if (model->alpha < 1.0f) {
			// faded by its node's level of detail: under a 32nd, not drawn
			float const a = (float) transparency * model->alpha;
			if (!(a >= 1.0f)) {
				continue;
			}
			transparency = (int) (a + 0.5f);
		}

		if ((header[0] & 0x300) == 0x200) {
			transparency /= 2;  // (drawn at half, Supermodel's reading)
		}

		for (int i = 0; i < n; i++) {
			Four const p = placeThrough(rows, vertex[i].x, vertex[i].y, vertex[i].z);
			memcpy(&clip[i].x, &p, sizeof(p));  // (x, y, z and w)
		}
		// A polygon the clipping would leave nothing of draws nothing: its lighting and the rest are skipped
		// (after the one check below that ends the model)
		if (surelyClipped(clip, n)) {
			if ((header[6] & 0x400) && (((header[3] >> 3) & 7) >= 6 || (header[3] & 7) >= 6)) {
				return;
			}
			continue;
		}
		// Its own normal against the way from the eye: past 0 it faces away. A one-sided polygon (header[1] bit
		// 4 clear) then isn't drawn, and a two-sided one is lit by its normals turned round (Supermodel's
		// reading; MAME works out a back face, then draws it anyway).
		float flip = 1.0f;
		if (facesAway(face, vertex, n, transform)) {
			if (!(header[1] & 0x10)) {
				if ((header[6] & 0x400) && (((header[3] >> 3) & 7) >= 6 || (header[3] & 7) >= 6)) {
					return;
				}
				continue;
			}
			flip = -1.0f;
		}
		// a polygon lit by its own normal: the same at every vertex
		float const faceDot = smooth || fixedShade || (header[6] & 0x10000) ? 0.0f :
			flip * lightDot(view, perScale, face[0], face[1], face[2], transform);
		float lodK = 0.0f, microK = 0.0f;
		uint32_t micro = 0;
		bool const textured = (header[6] & 0x400) != 0;
		// cut out: a 4-4-4-4 texture isn't, its 16 steps of alpha being used or not as its modes say
		// (Supermodel's reading)
		bool const cut = (header[6] & 0x80000000) && !(textured && ((header[6] >> 7) & 7) == 7);
		// translucent, or any transparency (mixRow). A texture's own alpha is used
		// when any of the three translucency mode bits is set (Supermodel's reading; MAME takes bit 0
		// only, which drew a mode 2 or 4 texture's clear texels as solid squares).
		// So is a cut out texture's edge with header[1] bit 7: translucent as filtered, not cut.
		bool const alpha = (header[6] & 0x1) || transparency < 32 || (cut && textured && (header[1] & 0x80)) ||
			((header[6] & 0x6) && textured);
		bool const clear = transparency < 32 || ((header[6] & 0x7) && textured);
		if (header[6] & 0x400) {
			int const tx = (int) ((((header[4] & 0x1f) << 1) | ((header[5] >> 7) & 1)) + model->texOffX) & 63;
			int const ty = (int) ((header[5] & 0x1f) + model->texOffY) & 31;
			bool const page = ((header[4] & 0x40) != 0) != (model->texPage != 0);
			lodK = hasLevels(w.r, page, tx, ty, (int) ((header[3] >> 3) & 7), (int) (header[3] & 7)) ?
				lodFor(view, header[5], face, vertex, n, transform) : -1e30f;
			if (header[2] & 0x10) {
				micro = 8 | ((header[2] >> 5) & 7) | (((header[2] >> 2) & 3) << 4);
				microK = lodK > -1e30f ? lodK : lodFor(view, header[5], face, vertex, n, transform);
			}
		}
		// its highlight, on a lit polygon: a smooth one's is the sun's cosine at the pixel to a power, a flat
		// one's how nearly the sun's reflection in it comes straight back along the view (z, without a power)
		int shine = 0;
		float shineK = 0.0f;
		if ((header[0] & 0x80) && (header[0] >> 26) && !(header[6] & 0x10000) && view->lightIntensity > 0.0f) {
			static float const mult[4] = {1.6f, 1.6f, 2.4f, 3.2f};
			int const power = (int) ((header[6] >> 5) & 3);
			shineK = (float) (header[0] >> 26) / 63.0f * view->lightIntensity * 255.0f;
			if (smooth) {
				shine = 1 + power;
				shineK *= mult[power];
			} else {
				float nz = 0.0f;
				for (int j = 0; j < 3; j++) {
					nz += face[j] * transform[j][2] * perScale;
				}
				float const back = view->light[2] - (2.0f * lightDot(view, perScale, face[0], face[1], face[2], transform) * nz);
				shine = back > 0.0f ? 5 : 0;
				shineK *= back < 1.0f ? back : 1.0f;
			}
		}
		for (int i = 0; i < n; i++) {
			clip[i].p[0] = vertex[i].u * uvScale * 256.0f;  // (8 bits below the texel for the filter)
			clip[i].p[1] = vertex[i].v * uvScale * 256.0f;
			clip[i].p[3] = 0.0f;
			float intensity;
			if ((header[6] & 0x10000) == 0) {
				float dot = fixedShade ? vertex[i].shade : smooth ? flip * lightDot(view, perScale, vertex[i].nx,
					vertex[i].ny, vertex[i].nz, transform) : faceDot;
				clip[i].p[3] = shine ? dot : 0.0f;
				// (a side turned from the sun darker than the ambient light, where the game has the Real3D
				// let it: model3Real3dRender. A translucent polygon never is: Supermodel's reading)
				dot = dot > 0.0f || (sunBelow && !clear) ? dot : 0.0f;
				intensity = ((dot * view->lightIntensity) + view->ambient) * 255.0f;
				// (past full only on Step 1.5 and later: Supermodel's reading; MAME holds every one to it)
				intensity = intensity < 0.0f ? 0.0f : intensity > 255.0f && step < 0x15 ? 255.0f : intensity;
			} else {
				// Step 1.5's luminous polygons are brighter than their color: by half, or a fixed-shaded one
				// by its own light and the ambient's (Supermodel's reading)
				intensity = step != 0x15 ? 255.0f : (fixedShade ? 1.0f + vertex[i].shade + view->ambient : 1.5f) * 255.0f;
				intensity = intensity > 0.0f ? intensity : 0.0f;
			}
			clip[i].p[2] = intensity;
		}

		if (!wholeInside(clip, n)) {
			n = clipAll(clip, n);
		}
		for (int i = 0; i < n; i++) {
			float const oow = 1.0f / clip[i].w;
			clip[i].x *= oow;
			clip[i].y *= oow;
			clip[i].z *= oow;
			clip[i].p[0] *= oow;
			clip[i].p[1] *= oow;
			clip[i].x = (((clip[i].x * 0.5f) + 0.5f) * view->viewportWidth) + view->viewportX;
			clip[i].y = (((clip[i].y * 0.5f) + 0.5f) * view->viewportHeight) + view->viewportY;
			clip[i].z = (((clip[i].z * 0.5f) + 0.5f) * (view->viewportFar - view->viewportNear)) + view->viewportNear;
		}

		bool colormod = false;
		uint32_t texture = 0;
		if (header[6] & 0x400) {
			int const texX = (int) ((((header[4] & 0x1f) << 1) | ((header[5] >> 7) & 1)) + model->texOffX) & 63;
			int const texY = (int) ((header[5] & 0x1f) + model->texOffY) & 31;
			bool const texPage = ((header[4] & 0x40) != 0) != (model->texPage != 0);
			int const texW = (int) ((header[3] >> 3) & 7), texH = (int) (header[3] & 7);
			int const format = (int) ((header[6] >> 7) & 7);
			// The texture is multiplied by the polygon's colour, whatever its format and translucent or not
			// (Supermodel's reading; MAME does so only with header[3] bit 7, never for a 4-4-4-4 texture or a
			// translucent polygon, which drew brown dust white). White leaves it as it is.
			colormod = color != 0xffffff;
			if (texW >= 6 || texH >= 6) {
				return;
			}
			// (decoded as it is drawn, after this display list's uploads, as MAME's are before its walk)
			texture = (uint32_t) texX << M3_TEX_X | (uint32_t) texY << M3_TEX_Y | (uint32_t) texW << M3_TEX_WIDTH |
				(uint32_t) texH << M3_TEX_HEIGHT | (uint32_t) format << M3_TEX_FORMAT | (texPage ? 1u << M3_TEX_PAGE : 0) |
				((header[6] & 0x80000000) && format >= 1 && format <= 4 ? 1u << M3_TEX_CONTOUR : 0) |
				(((header[6] >> 24) & 0x7f) == 2 ? 1u << M3_TEX_INVERT : 0);
		}
		for (int i = 2; i < n; i++) {
			struct Tri* const t = pushTri(to);
			if (!t) {
				return;
			}
			t->v[0] = clip[0];
			t->v[1] = clip[i - 1];
			t->v[2] = clip[i];
			t->texture = texture;
			t->lodK = lodK;
			t->micro = micro;
			t->microK = microK;
			t->order = ((header[6] & 0x8) ? 1 : 0) | ((header[6] & 0x10) ? 2 : 0);
			t->depth = (header[6] & 0x8) ? 512.0f / 513.0f : 1.0f;
			to->ordered |= t->order != 0;
			t->clear = alpha;
			t->half = (uint8_t) (header[6] >> 17 & 1);
			t->sided = 0;
			t->edges = (uint8_t) ((i == 2 && !onBorder(view, &clip[0], &clip[1]) ? 1 : 0) |
				(!onBorder(view, &clip[i - 1], &clip[i]) ? 2 : 0) | (i == n - 1 && !onBorder(view, &clip[i], &clip[0]) ? 4 : 0));
			t->shine = shine;
			t->shineK = shineK;
			t->transparency = transparency;
			t->color = color;
			t->fogStart = view->fogStart;
			t->fogDensity = view->fogDensity;
			t->fogI = (float) ((header[6] >> 11) & 0x1f) / 16.0f;
			t->fogColor = view->fogColor;
			t->port = view->port;
			t->param = ((header[6] & 0x10000) ? 0 : TP_LIT) | ((header[4] & 0x40) ? TP_PAGE : 0) | ((header[6] & 0x400) ? TP_TEXTURE : 0) |
				((header[2] & 0x2) ? TP_MIRROR_U : 0) | ((header[2] & 0x1) ? TP_MIRROR_V : 0) |
				(cut ? TP_ALPHA_TEST : 0) | (colormod ? TP_COLOR_MOD : 0) |
				((header[3] & 0x80) ? 0 : TP_CLAMP_U) | ((header[3] & 0x40) ? 0 : TP_CLAMP_V) |
				((header[6] & 0x7) ? TP_TEX_ALPHA : 0);
		}
	}
}

// ---- The display list (MAME's traverse_list4, traverse_list, process_link, draw_block, draw_viewport)

// ---- The models shared out
//
// The walk puts the models it meets in chunks, in order, each of one viewport's. Without the threads that
// help the drawing it makes a chunk's triangles as the chunk is full. With them, whichever of them (and the board,
// while it waits for the drawing) comes for the next takes it, while the walk goes on; each has its own triangles, and
// they are put together in the chunks' order (joinChunks): what one thread would have made.
enum { CHUNK_MODELS = 4, CHUNKS = 4096, SHARES = 4 };
static struct Chunk {
	struct View view;
	struct Model model[CHUNK_MODELS];
	int count;
	// its triangles: whose, and which of those
	int share, first, tris;
	bool ordered;
} chunks[CHUNKS];
static uint16_t shareList[SHARES][TRI_BUFFER];
static struct Sink shares[SHARES], alone;  // (alone: without sharing, all of them)
static bool sharing;  // (the walk's alone)
static int filling;   // the chunk the walk fills
// Under bandLock: the chunks ready to be made, taken and made
static int chunksReady, chunksTaken, chunksMade;

static pthread_mutex_t bandLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t bandCond = PTHREAD_COND_INITIALIZER;

static void makeChunk(struct Chunk* c, struct Sink* to) {
	for (int i = 0; i < c->count && !dropped(); i++) {
		drawModel(&c->model[i], &c->view, to);
	}
}

// Makes the next chunk ready, with bandLock held (let go meanwhile); whether there was one.
static bool takeChunk(int share) {
	if (chunksTaken == chunksReady) {
		return false;
	}
	struct Chunk* const c = &chunks[chunksTaken++];
	pthread_mutex_unlock(&bandLock);
	struct Sink* const to = &shares[share];
	c->share = share;
	c->first = to->count;
	to->ordered = false;
	makeChunk(c, to);
	c->tris = to->count - c->first;
	c->ordered = to->ordered;
	pthread_mutex_lock(&bandLock);
	if (++chunksMade == chunksReady) {
		pthread_cond_broadcast(&bandCond);
	}
	return true;
}

// Every chunk so far made, and its triangles put with the picture's
static void joinChunks(void) {
	pthread_mutex_lock(&bandLock);
	while (takeChunk(0)) {
	}
	while (chunksMade < chunksReady) {
		pthread_cond_wait(&bandCond, &bandLock);
	}
	int const count = chunksReady;
	chunksReady = chunksTaken = chunksMade = 0;
	pthread_mutex_unlock(&bandLock);
	for (int i = 0; i < count; i++) {
		const struct Chunk* const c = &chunks[i];
		int const n = c->tris < TRI_BUFFER - w.triCount ? c->tris : TRI_BUFFER - w.triCount;
		memcpy(&order[w.triCount], &shares[c->share].list[c->first], sizeof(uint16_t) * (size_t) n);
		w.triCount += n;
		w.priorityTris[c->view.pri] += n;
		w.ordered[c->view.pri] |= c->ordered;
	}
	for (int i = 0; i < SHARES; i++) {
		shares[i].count = 0;
	}
	filling = 0;
	chunks[0].count = 0;
}

// The chunk being filled is as it will be
static void closeChunk(void) {
	struct Chunk* const c = &chunks[filling];
	if (!c->count) {
		return;
	}
	if (!sharing) {
		alone.ordered = false;
		makeChunk(c, &alone);
		w.priorityTris[c->view.pri] += alone.count - w.triCount;
		w.ordered[c->view.pri] |= alone.ordered;
		w.triCount = alone.count;
		c->count = 0;
		return;
	}
	if (++filling < CHUNKS) {
		chunks[filling].count = 0;
	}
	pthread_mutex_lock(&bandLock);
	chunksReady++;
	pthread_cond_signal(&bandCond);
	pthread_mutex_unlock(&bandLock);
	if (filling == CHUNKS) {
		joinChunks();
	}
}

static void addModel(uint32_t addr) {
	struct Chunk* const c = &chunks[filling];
	if (!c->count) {
		c->view = w.view;
	}
	struct Model* const m = &c->model[c->count++];
	m->addr = addr;
	m->box = addr >= 0x100000 ? boundsOf(addr) : NULL;
	memcpy(m->matrix, w.stack[w.stackPtr], sizeof(m->matrix));
	m->scale = w.modelScale;
	m->alpha = w.modelAlpha;
	m->texOffX = w.texOffX;
	m->texOffY = w.texOffY;
	m->texPage = w.texPage;
	if (c->count == CHUNK_MODELS) {
		closeChunk();
	}
}

static void drawBlock(uint32_t address);

// The Real3D's 16-bit float (a culling node's radii): sign, a 6-bit exponent biased by 32 and 9 bits
// of fraction, as the top of its 32-bit one.
static float proFloat16(uint32_t f) {
	uint32_t const a = f << 15;
	uint32_t e = (a & 0x7e000000) >> 25;
	e = e <= 31 ? e + 127 : e + 127 - 64;
	return u2f((a & 0x80000000) | (e << 23) | ((a & 0x1ffffff) >> 2));
}

static void traverseList(uint32_t address) {
	if (w.listDepth > 2) {
		return;
	}
	w.listDepth++;
	// Bit 25 of an entry ends the list; bit 24 marks an entry the list skips (as Supermodel reads it; MAME
	// draws it). A Step 2.0 football game ends some lists with 03030000, where a unit-sized object waits at
	// the camera with no transform: drawn, it covers the picture.
	uint32_t ptr = 0;
	for (;;) {
		uint32_t const a = mem(address + ptr++);
		if (a & 0x02000000) {
			break;
		}
		if (a == 0 || ((a >> 24) & ~1u) != 0) {
			ptr--;
			break;
		}
		if (ptr >= 0x100000) {
			break;  // (no end in the RAM: MAME would read on past it)
		}
	}
	while (ptr > 0) {
		uint32_t const e = mem(address + --ptr), a = e & 0xffffff;
		if ((e & 0x01000000) == 0 && a != 0 && a != 0x800800) {
			drawBlock(a);
		}
	}
	w.listDepth--;
}

static void processLink(uint32_t link) {
	if (link == 0 || link == 0x0fffffff || link == 0x00800800 || link == 0x01000000) {
		return;
	}
	switch (link >> 24) {
	case 0x00:
		drawBlock(link & 0xffffff);
		break;
	case 0x01: case 0x03:
		addModel(link & 0xffffff);
		break;
	case 0x04:
		traverseList(link & 0xffffff);
		break;
	}
}

static void drawBlock(uint32_t address) {
	if (++w.nodes > NODE_BUDGET || dropped()) {
		return;
	}
	int const offset = step < 0x15 ? 2 : 0;
	uint32_t const n0 = mem(address);
	// Both discard bits: the node, its children and its siblings not drawn (as Supermodel has it)
	if ((n0 & 0x300) == 0x300) {
		return;
	}
	uint32_t const link = mem(address + 7 - (uint32_t) offset);
	int const nodeMatrix = (int) (mem(address + 3 - (uint32_t) offset) & 0xfff);
	Matrix matrix;
	loadMatrix(nodeMatrix, matrix);
	if (w.stackPtr + 1 >= MATRIX_STACK) {
		return;  // (MAME stops with an error)
	}
	w.stackPtr++;
	memcpy(w.stack[w.stackPtr], w.stack[w.stackPtr - 1], sizeof(Matrix));
	if (n0 & 0x10) {
		Matrix t = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f},
			{memf(address + 4 - (uint32_t) offset), memf(address + 5 - (uint32_t) offset), memf(address + 6 - (uint32_t) offset), 1.0f}};
		multiply(t, w.stack[w.stackPtr], w.stack[w.stackPtr]);
	} else if (nodeMatrix != 0) {
		multiply(matrix, w.stack[w.stackPtr], w.stack[w.stackPtr]);
	}
	int const offX = w.texOffX, offY = w.texOffY, page = w.texPage;
	float const scale = w.modelScale, alpha = w.modelAlpha;
	bool const noCulling = w.noCulling;
	if (offset == 0) {
		uint32_t const n1 = mem(address + 1);
		if (n1 & 1) {
			w.modelScale = u2f(n1 & ~3u);
		}
		if (n1 & 2) {
			w.noCulling = true;
		}
		uint32_t const n2 = mem(address + 2);
		if (n2 & 0x8000) {
			w.texOffX = (int) ((n2 >> 7) & 0x3f);
			w.texOffY = (int) (n2 & 0x1f);
			w.texPage = (int) ((n2 >> 14) & 1);
		}
	}
	// The level of detail, as Supermodel has it: the node's blend radius over its distance, against the
	// four levels' delete sizes in the viewport's table (7f: none). Past the last level's the node is
	// gone; a level fades out, by its blend factor, into the next one drawn under it.
	uint32_t const lodPtr = (mem(address + 3 - (uint32_t) offset) >> 12) & 0x7f;
	bool const noLod = w.noCulling || lodPtr == 0x7f;
	float lodScale = 0.0f;
	uint32_t const table = w.lodTable + lodPtr * 8;
	if (!noLod) {
		float const* const t = w.stack[w.stackPtr][3];
		float const radius = proFloat16(mem(address + 9 - (uint32_t) offset) >> 16) * w.modelScale;
		lodScale = radius / sqrtf((t[0] * t[0]) + (t[1] * t[1]) + (t[2] * t[2]));
		lodScale = lodScale > 0.0f ? lodScale : 0.0f;  // (and a NaN 0)
	}
	if (noLod || lodScale >= memf(table + 6)) {
		if (n0 & 0x08) {
			// (MAME: the first level always, as a model)
			uint32_t const list = link & 0xffffff;
			// (the first level marked valid, bit 24, its delete size passed; or the last)
			int level = 0;
			while (level < 3 && !((noLod || lodScale >= memf(table + (uint32_t) level * 2)) && (mem(list + (uint32_t) level) & 0x1000000))) {
				level++;
			}
			float fade = noLod ? 1.0f : memf(table + (uint32_t) level * 2 + 1) * (lodScale - memf(table + (uint32_t) level * 2));
			fade = fade > (31.0f / 32.0f) ? 1.0f : fade >= (1.0f / 32.0f) ? fade : 0.0f;  // (a NaN 0)
			float const parent = w.modelAlpha;
			for (int k = 0; k < 2; k++) {
				w.modelAlpha = k == 0 ? parent * fade : parent * (1.0f - fade);
				uint32_t const target = mem(list + (uint32_t) level + (uint32_t) k) & 0xffffff;
				if (link & 0x01000000) {
					addModel(target);
				} else {
					drawBlock(target);
				}
				if (fade >= 1.0f || level == 3) {
					break;
				}
			}
		} else {
			if (!noLod) {
				float fade = memf(table + 7) * (lodScale - memf(table + 6));
				w.modelAlpha *= fade < 1.0f ? (fade > 0.0f ? fade : 0.0f) : 1.0f;
			}
			processLink(link);
		}
	}
	w.modelScale = scale;
	w.modelAlpha = alpha;
	w.noCulling = noCulling;
	w.texOffX = offX;
	w.texOffY = offY;
	w.texPage = page;
	w.stackPtr--;
	if ((n0 & 0x7) != 0x6) {
		processLink(mem(address + 8 - (uint32_t) offset));
	}
}

// MAME's projection, its matrix taken row by row, gives a w of 2fn/(f-n) times the distance in view
// (about 2): what the fog and the spotlight, Supermodel's readings, are measured in.
static inline float wPerZ(const struct View* view) {
	return (2.0f * view->viewportFar * view->viewportNear) / (view->viewportFar - view->viewportNear);
}

static void drawViewport(int pri, uint32_t address, int depth) {
	uint32_t const link = mem(address + 1);
	if (link != 0x01000000 && link != 0 && depth < VIEWPORT_DEPTH) {
		drawViewport(pri, link, depth + 1);
	}
	uint32_t node[38];
	for (uint32_t i = 0; i < 38; i++) {
		node[i] = mem(address + i);
	}
	if (pri != (int) ((node[0] >> 3) & 3)) {
		return;
	}

	w.view.viewportX = (float) (node[26] & 0xffff) / 16.0f;       // 12.4
	w.view.viewportY = (float) ((node[26] >> 16) & 0xffff) / 16.0f;
	w.view.viewportWidth = (float) (node[20] & 0xffff) / 4.0f;    // 14.2
	w.view.viewportHeight = (float) ((node[20] >> 16) & 0xffff) / 4.0f;
	w.view.viewportNear = 1.0f;
	w.view.viewportFar = 100000.0f;
	// The frustum's angles from its clipping planes' normals (MAME's reading), unless a plane disagrees
	// with the projection itself, words 8 to 11 (1 over the width and height at a distance of 1, and the
	// centre's place across them), which the Real3D draws by (as Supermodel has it): one game's top
	// viewport gives its bottom plane the left one's number, and its letterbox bars, drawn there, would
	// cross the picture.
	float const cv = u2f(node[8]), cw = u2f(node[9]), io = u2f(node[10]), jo = u2f(node[11]);
	float left = (float) atan2(u2f(node[12]), u2f(node[13]));
	float right = -(float) atan2(u2f(node[16]), -u2f(node[17]));
	float top = (float) atan2(u2f(node[14]), u2f(node[15]));
	float bottom = -(float) atan2(u2f(node[18]), -u2f(node[19]));
	if (cv > 0.0f && cw > 0.0f) {
		float const l = atanf(jo / cv), r = -atanf((1.0f - jo) / cv);
		float const t = atanf(io / cw), b = -atanf((1.0f - io) / cw);
		left = fabsf(left - l) < 0.01f ? left : l;
		right = fabsf(right - r) < 0.01f ? right : r;
		top = fabsf(top - t) < 0.01f ? top : t;
		bottom = fabsf(bottom - b) < 0.01f ? bottom : b;
	}
	setProjection(left, right, top, bottom, w.view.viewportNear, w.view.viewportFar);
	w.matrixBase = node[22];
	w.view.cota = u2f(node[3]);
	w.lodTable = node[23] & 0xffffff;
	w.modelScale = 1.0f;
	w.modelAlpha = 1.0f;
	w.noCulling = false;
	// The sun's direction, toward it, in this renderer's view space (y down: Supermodel's x, -y and -z
	// read into it, where MAME takes word 4 unturned)
	w.view.light[0] = u2f(node[5]);
	w.view.light[1] = u2f(node[6]);
	w.view.light[2] = -u2f(node[4]);
	// (its strength, held to 0 to 1: Supermodel's reading; a not-a-number is 0)
	float const sun = u2f(node[7]);
	w.view.lightIntensity = sun > 0.0f ? (sun < 1.0f ? sun : 1.0f) : 0.0f;
	w.view.ambient = (float) (uint8_t) (node[36] >> 8) / 256.0f;
	// Fog, as Supermodel reads it: the color (node 34), the density (35, its size), the start
	// (37's low half, signed, over 255) and the fog ambient (37's bits 16-23, over 255) the color is
	// taken by. A density of 99999 or more, or not a number, is 0: the games' library writes 99999, for
	// 1 over the fog's end less its start, when the two are the same, and the fog would otherwise cover
	// everything.
	float density = fabsf(u2f(node[35]));
	if (!(density < 99999.0f)) {
		density = 0.0f;
	}
	uint32_t const amb = (node[37] >> 16) & 0xff;
	w.view.fogColor = 0;
	for (int k = 0; k < 24; k += 8) {
		w.view.fogColor |= (((((node[34] >> k) & 0xff) * amb) + 127) / 255) << k;
	}
	w.view.fogStart = (float) (int16_t) (node[37] & 0xffff) / 255.0f;
	// (the density over a view distance, and the triangles' w is MAME's projection's, 2fn/(f-n) times it)
	w.view.fogDensity = density / wPerZ(&w.view);
	w.view.port = -1;
	if (w.portCount < (int) (sizeof(w.ports) / sizeof(w.ports[0]))) {
		struct Port* const p = &w.ports[w.view.port = w.portCount++];
		*p = (struct Port) {pri, (int) w.view.viewportX, (int) w.view.viewportY, (int) w.view.viewportWidth, (int) w.view.viewportHeight,
			node[34] & 0xffffff, (uint8_t) node[32], (uint8_t) node[36], (uint8_t) (node[36] >> 16), (uint8_t) amb,
			w.view.fogStart, w.view.fogDensity, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f / wPerZ(&w.view), 0, 0, false};
		uint32_t const sizeX = node[30] >> 16, sizeY = node[29] >> 16;
		p->spotX = (float) (int16_t) node[30] / 8.0f;  // (13.3)
		p->spotY = (float) (int16_t) node[29] / 8.0f;
		p->spotW = roundf(2047.0f / (float) (sizeX > 1 ? sizeX : 1));
		p->spotH = roundf(2047.0f / (float) (sizeY > 1 ? sizeY : 1));
		p->spotStart = 1.0f / u2f(node[33]);
		p->spotExtent = fabsf(u2f(node[31]));
		p->spotColor = (node[32] >> 11) & 7;
		uint32_t const fogBits = (node[32] >> 8) & 7, att = p->fogAtt;
		p->spotFog = 0;
		for (int k = 0; k < 3; k++) {
			if (fogBits & (1u << k)) {
				p->spotFog |= (((((node[34] >> (k * 8)) & 0xff) * att) + 127) / 255) << (k * 8);
			}
		}
		// (a NaN or past-infinite start lights nothing)
		p->spot = ((p->spotColor && p->spotExtent > 0.0f) || p->spotFog) && p->spotStart < INFINITY;
		if (!(p->spotExtent < INFINITY)) {
			p->spot = false;
		}
	}
	loadMatrix(0, w.view.coordinateSystem);
	w.texOffX = w.texOffY = w.texPage = 0;
	w.view.pri = pri;
	processLink(node[2]);
	closeChunk();
}

// ---- Drawing (MAME's model3_renderer, by poly.h's render_triangle)

struct RVtx {
	float x, y;
	float p[5];
};

struct TriData {
	const struct Tex* texture;
	uint32_t color, param;
	int transparency;
	bool fog;  // any fog at all
	float fogStart, fogDensity, fogScale;  // fogScale: the polygon's fog intensity times 256
	uint32_t fogRB, fogG;  // the fog color's red and blue, and its green
	const struct Port* spot;  // its viewport's spotlight (NULL: none)
	float lodK;  // its texture's level of detail (struct Tri's)
	uint8_t half;  // a translucent one's half of the checkerboard
	int shine;  // its highlight: struct Tri's, and the cosine across the picture, from its corners
	float shineK, shine0, shineX, shineY;
	const struct Tex* micro;  // its detail texture (NULL: none), its scale and blend as shifts, and its level
	int microShift, microMin;
	float microK;
	uint16_t id;  // which it is, for its edges (triOf)
};

// How much of a pixel is fog, in 256ths, at its own w (as Supermodel's; MAME's z buffer has it in straight lines)
static inline uint32_t fogAt(const struct TriData* td, float z) {
	float f = td->fogStart + (z * td->fogDensity);
	f = f > 0.0f ? (f < 1.0f ? f : 1.0f) : 0.0f;
	uint32_t const k = (uint32_t) ((f * td->fogScale) + 0.5f);
	return k < 256 ? k : 256;  // an intensity past 1 is all fog
}

// The pixel's color c with the triangle's fog at its w, z: each channel (c's times 256 - k plus the
// fog's times k) over 256, two channels at a time (neither sum reaches 2^16, so none carries over).
static inline uint32_t fogged(uint32_t c, const struct TriData* td, float ooz) {
	if (!td->fog) {
		return c;
	}
	uint32_t const k = fogAt(td, 1.0f / ooz);
	uint32_t const j = 256 - k;
	uint32_t const rb = ((((c & 0xff00ff) * j) + td->fogRB * k) >> 8) & 0xff00ff;
	uint32_t const g = ((((c & 0xff00) * j) + td->fogG * k) >> 8) & 0xff00;
	return rb | g;
}

// The highlight at a pixel, 0 to 255: added to each channel after the light, and the least alpha of a
// translucent pixel (Supermodel's reading: a reflection on glass is as solid as it is bright).
static uint32_t shineAt(const struct TriData* td, int x, int y) {
	float k = td->shineK;
	if (td->shine < 5) {
		float c = td->shine0 + (((float) x + 0.5f) * td->shineX) + (((float) y + 0.5f) * td->shineY);
		c = c > 0.0f ? (c < 1.0f ? c : 1.0f) : 0.0f;
		c *= c;
		c *= c;
		c *= c;
		for (int i = 1; i < td->shine; i++) {
			c *= c;
		}
		k *= c;
	}
	return k < 255.0f ? (uint32_t) k : 255;
}

static inline uint32_t addShine(uint32_t c, uint32_t k) {
	uint32_t o = c & 0xff000000;
	for (int s = 0; s < 24; s += 8) {
		uint32_t const ch = ((c >> s) & 0xff) + k;
		o |= (ch < 255 ? ch : 255) << s;
	}
	return o;
}

// A translucent pixel's alpha with its highlight's
static inline uint32_t shineAlpha(const struct TriData* td, uint32_t alpha, int x, int y) {
	if (__builtin_expect(td->shine, 0)) {
		uint32_t const k = shineAt(td, x, y);
		return k > alpha ? k : alpha;
	}
	return alpha;
}

// A pixel lit with its viewport's spotlight, as Supermodel has it: the ellipse's strength at the pixel
// (1 less the square of its distance over the size, at least 0), times the light's at its w (full from
// the start to the start plus extent, then 1 over the square of 1 plus how far past over 1 plus the
// extent); its color adds to the polygon's light (in, 0 to 255), and on the fog, by the ellipse's alone
// past the start, to the fog's color.
static uint32_t spotShaded(uint32_t c, const struct TriData* td, float in, int x, int y, float ooz) {
	const struct Port* const p = td->spot;
	float const z = 1.0f / ooz, d0 = z * p->zPerW;  // (w, for the fog, and the distance, for the light)
	float const ex = ((float) x + 0.5f - p->spotX) / p->spotW, ey = ((float) y + 0.5f - p->spotY) / p->spotH;
	float e = 1.0f - ((ex * ex) + (ey * ey));
	e = e > 0.0f ? e : 0.0f;
	bool const on = d0 >= p->spotStart;
	float lobe = 0.0f;
	if (on && p->spotExtent > 0.0f && e > 0.0f) {
		float d = p->spotStart + p->spotExtent - d0;
		d = d < 0.0f ? d : 0.0f;
		float const q = (d / (1.0f + p->spotExtent)) - 1.0f;
		lobe = e / (q * q);
	}
	uint32_t o;
	if ((td->param & TP_LIT) && p->spotColor && lobe > 0.0f) {
		o = 0;
		float const base = (float) toInt(in);
		for (int k = 0; k < 3; k++) {
			float const light = base + ((p->spotColor & (1u << k)) ? lobe * 255.0f : 0.0f);
			uint32_t const l = light < 0.0f ? 0 : light > 65535.0f ? 65535 : (uint32_t) (int32_t) light;
			uint32_t const ch = (((c >> (k * 8)) & 0xff) * l) >> 8;
			o |= (ch > 255 ? 255 : ch) << (k * 8);
		}
	} else {
		o = scaleImm(c, toInt(in));
	}
	if (td->shine) {
		o = addShine(o, shineAt(td, x, y));
	}
	if (!td->fog) {
		return o;
	}
	float f = td->fogStart + (z * td->fogDensity);
	f = f > 0.0f ? (f < 1.0f ? f : 1.0f) : 0.0f;
	uint32_t k = (uint32_t) ((f * td->fogScale) + 0.5f);
	k = k < 256 ? k : 256;
	float const fe = on ? e : 0.0f;
	uint32_t r = 0;
	for (int s = 0; s < 24; s += 8) {
		float const fc = (float) (((td->fogRB | td->fogG) >> s) & 0xff) + (fe * (float) ((p->spotFog >> s) & 0xff));
		uint32_t const fch = fc > 255.0f ? 255 : (uint32_t) (fc + 0.5f);
		r |= (((((o >> s) & 0xff) * (256 - k)) + (fch * k)) >> 8) << s;
	}
	return r;
}

// The pixel's color c, lit by in and fogged at 1/w ooz (spotShaded for a spotlight's viewport)
static inline uint32_t shaded(uint32_t c, const struct TriData* td, float in, int x, int y, float ooz) {
	if (__builtin_expect(td->spot != NULL, 0)) {
		return spotShaded(c, td, in, x, y, ooz);
	}
	c = scaleImm(c, toInt(in));
	if (__builtin_expect(td->shine, 0)) {
		c = addShine(c, shineAt(td, x, y));
	}
	return fogged(c, td, ooz);
}

// Whether any of the triangle's pixels takes some fog. Fog grows with w (the density is its
// size), so the farthest corner's, a little farther for the steps' rounding, says: a quarter of a
// 256th there is none anywhere, as each pixel's rounds to the nearest.
static bool anyFog(const struct Tri* tri) {
	if (!(tri->fogI > 0.0f) || (tri->fogDensity == 0.0f && !(tri->fogStart > 0.0f))) {
		return false;
	}
	float far = tri->v[0].w > tri->v[1].w ? tri->v[0].w : tri->v[1].w;
	far = far > tri->v[2].w ? far : tri->v[2].w;
	float const f = tri->fogStart + (far * 1.01f * tri->fogDensity);
	return !(f * tri->fogI * 256.0f < 0.25f);
}

// A pixel as drawn, before the rows are mixed (mixRow), is the color, and in the top byte 0 for nothing, 255 for
// solid or a translucent pixel's alpha. Each row's part that a translucent polygon crosses, first to last (none:
// the last is under the first; each written by the band that draws the row):
static struct {
	int16_t first, last;
} mixed[FB_H];

// The smoothing of polygons' edges (Supermodel's reading; MAME has none). A pixel's edge is its polygon's nearest
// side, if under a pixel from its centre: along x to a steep side, along y to a shallow one. In the code's top two
// bits which neighbour is that way (left, right, above, below), under them 1 plus how far, in 62nds; 0 is none. The
// spans leave which triangle each pixel is (1 plus its place in tris; 0 none), and the codes are found from it once
// all are drawn, only where a neighbour is another's: a side under a pixel off lies between the two.
#define EDGE_ONE 62
static uint16_t triOf[FB_W * FB_H];
static struct Sides sidesFor[TRI_BUFFER];
static bool smoothing;  // off: no ids kept, no edges found

void model3Real3dSmooth(bool on) {
	if (on != smoothing) {
		model3Real3dWait();
		smoothing = on;
		drawnAsIs = false;
	}
}

static bool exact = true;  // (a scene's)

void model3Real3dExact(bool on) {
	if (on != exact) {
		model3Real3dWait();
		exact = on;
	}
}

static void sidesOf(struct Sides* to, const struct Tri* tri) {
	to->steep = 0;
	for (int i = 0; i < 3; i++) {
		const struct ClipVertex *const a = &tri->v[i], *const b = &tri->v[(i + 1) % 3];
		float const ex = b->x - a->x, ey = b->y - a->y;
		if (!(tri->edges >> i & 1) || fabsf(ex) + fabsf(ey) < 0.0001f) {
			to->at[i] = 1000000.0f;
			to->perX[i] = to->perY[i] = 0.0f;
		} else if (fabsf(ey) >= fabsf(ex)) {
			to->steep |= (uint8_t) (1 << i);
			to->perX[i] = -1.0f;
			to->perY[i] = ex / ey;
			to->at[i] = a->x - (a->y * to->perY[i]);
		} else {
			to->perY[i] = -1.0f;
			to->perX[i] = ey / ex;
			to->at[i] = a->y - (a->x * to->perX[i]);
		}
	}
}

static inline float sideFrom(const struct Sides* s, int i, float x, float y) {
	return s->at[i] + (x * s->perX[i]) + (y * s->perY[i]);
}

static inline uint8_t edgeAt(const struct Sides* s, int x, int y) {
	float const px = (float) x + 0.5f, py = (float) y + 0.5f;
	float const o0 = sideFrom(s, 0, px, py), o1 = sideFrom(s, 1, px, py), o2 = sideFrom(s, 2, px, py);
	float off = o0;
	int side = 0;
	if (fabsf(o1) < fabsf(off)) {
		off = o1, side = 1;
	}
	if (fabsf(o2) < fabsf(off)) {
		off = o2, side = 2;
	}
	float const far = fabsf(off);
	return far < 1.0f ? (uint8_t) ((s->steep >> side & 1 ? 0 : 0x80) | (off < 0.0f ? 0 : 0x40) |
		(1 + (int) ((far * EDGE_ONE) + 0.5f))) : 0;
}

typedef void (*SpanFn)(uint32_t* fb, int y, int x0, int x1, const float* start, const float* dpdx, const struct TriData* d);

static int32_t roundCoordinate(float value) {
	if (value >= 2147483648.0f) {
		return INT32_MAX;
	}
	float const ipart = floorf(value);
	if (ipart < -2147483648.0f) {
		return INT32_MIN;
	}
	return toInt(ipart) + (value - ipart > 0.5f ? 1 : 0);
}

// The rows a band draws: top to bottom, not including bottom (all of them: 0 and FB_H). Each row of a
// triangle is worked out from its y alone, so the bands draw what one would.
struct Rows {
	int32_t top, bottom;
};

static void renderTriangle(uint32_t* fb, int np, const struct RVtx* a, const struct RVtx* b, const struct RVtx* c,
		SpanFn span, const struct TriData* d, const struct Rows* rows) {
	const struct RVtx *v1 = a, *v2 = b, *v3 = c, *t;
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
	int32_t const v1yclip = v1y > rows->top ? v1y : rows->top;
	int32_t const v3yclip = v3y < rows->bottom ? v3y : rows->bottom;
	if (v3yclip - v1yclip <= 0) {
		return;
	}
	float const dxdy12 = (v2->y == v1->y) ? 0.0f : (v2->x - v1->x) / (v2->y - v1->y);
	float const dxdy13 = (v3->y == v1->y) ? 0.0f : (v3->x - v1->x) / (v3->y - v1->y);
	float const dxdy23 = (v3->y == v2->y) ? 0.0f : (v3->x - v2->x) / (v3->y - v2->y);
	float pstart[5], pdx[5], pdy[5];
	float const a00 = v2->y - v3->y, a01 = v3->x - v2->x, a02 = v2->x * v3->y - v3->x * v2->y;
	float const a10 = v3->y - v1->y, a11 = v1->x - v3->x, a12 = v3->x * v1->y - v1->x * v3->y;
	float const a20 = v1->y - v2->y, a21 = v2->x - v1->x, a22 = v1->x * v2->y - v2->x * v1->y;
	float const det = a02 + a12 + a22;
	if (fabsf(det) < 0.00001f) {
		for (int i = 0; i < np; i++) {
			pdx[i] = pdy[i] = 0.0f;
			pstart[i] = v1->p[i];
		}
	} else {
		float const idet = 1.0f / det;
		for (int i = 0; i < np; i++) {
			pdx[i] = idet * (v1->p[i] * a00 + v2->p[i] * a10 + v3->p[i] * a20);
			pdy[i] = idet * (v1->p[i] * a01 + v2->p[i] * a11 + v3->p[i] * a21);
			pstart[i] = idet * (v1->p[i] * a02 + v2->p[i] * a12 + v3->p[i] * a22);
		}
	}
	for (int32_t y = v1yclip; y < v3yclip; y++) {
		float const fully = (float) y + 0.5f;
		float const startx = v1->x + (fully - v1->y) * dxdy13;
		float const stopx = fully < v2->y ? v1->x + (fully - v1->y) * dxdy12 : v2->x + (fully - v2->y) * dxdy23;
		int32_t istartx = roundCoordinate(startx), istopx = roundCoordinate(stopx);
		if (istartx > istopx) {
			int32_t const s = istartx;
			istartx = istopx;
			istopx = s;
		}
		istartx = istartx > 0 ? istartx : 0;
		istopx = istopx < FB_W ? istopx : FB_W;
		if (istartx >= istopx) {
			continue;
		}
		float const fullstartx = (float) istartx + 0.5f;
		float start[5];
		for (int i = 0; i < np; i++) {
			start[i] = pstart[i] + fullstartx * pdx[i] + fully * pdy[i];
		}
		span(fb, y, istartx, istopx, start, pdx, d);
	}
}

// TEX_FETCH_BILINEAR: the texel at (u, v) in 256ths, perspective-corrected.
// A cut out texture's four texels before they are blended (00, 01 to its right, 10 below, 11): a clear one
// takes the colour of a neighbour that isn't, so the edge doesn't take the clear colour in (Supermodel's
// reading)
static __attribute__((noinline)) uint32_t bilinearCut(uint32_t c00, uint32_t c01, uint32_t c10, uint32_t c11, uint8_t u,
		uint8_t v) {
	uint32_t c[4] = {c00, c01, c10, c11};
	static const uint8_t next[4][2] = {{1, 2}, {0, 3}, {0, 3}, {2, 1}};
	for (int i = 0; i < 4; i++) {
		for (int k = 0; k < 2; k++) {
			uint32_t* const to = &c[next[i][k]];
			if (c[i] >> 24 > *to >> 24) {
				*to = (*to & 0xff000000) | (c[i] & 0xffffff);
			}
		}
	}
	return bilinear(c[0], c[1], c[2], c[3], u, v);
}

// Level k's texel at u, v (8 bits below level 0's texel), bilinear from its four
static inline uint32_t texLevel(const struct Tex* t, int k, uint32_t u, uint32_t v, uint32_t umask, uint32_t vmask,
		uint32_t param) {
	u >>= k;
	v >>= k;
	umask >>= k;
	vmask >>= k;
	// (a texel's middle is half a texel in: a whole texture runs from 0 to its size, not to its last texel)
	uint32_t const u0 = (u >> 8) & umask, v0 = (v >> 8) & vmask;
	u -= 128;
	v -= 128;
	uint32_t u1 = (u >> 8) & umask, v1 = (v >> 8) & vmask;
	uint32_t u2 = (u1 + 1) & umask, v2 = (v1 + 1) & vmask;
	// (a texture that doesn't wrap smoothly: its last texel is not blended with its first, at either end)
	u1 = u2 == 0 && u0 == 0 && (param & TP_CLAMP_U) ? 0 : u1;
	v1 = v2 == 0 && v0 == 0 && (param & TP_CLAMP_V) ? 0 : v1;
	u2 = u2 == 0 && (param & TP_CLAMP_U) ? u1 : u2;
	v2 = v2 == 0 && (param & TP_CLAMP_V) ? v1 : v2;
	uint32_t const c00 = fetchLevel(t, k, u1, v1), c01 = fetchLevel(t, k, u2, v1), c10 = fetchLevel(t, k, u1, v2),
		c11 = fetchLevel(t, k, u2, v2);
	if ((param & TP_ALPHA_TEST) && (((c00 ^ c01) | (c00 ^ c10) | (c00 ^ c11)) >> 24)) {
		return bilinearCut(c00, c01, c10, c11, (uint8_t) u, (uint8_t) v);
	}
	return bilinear(c00, c01, c10, c11, (uint8_t) u, (uint8_t) v);
}

// texLevel as a Pixel: its four texels are nearly always side by side (not across the texture's end or its
// mirrored half's), and read as two pairs.
static inline Pixel texPixel(const struct Tex* t, int k, uint32_t u, uint32_t v, uint32_t umask, uint32_t vmask,
		uint32_t param) {
	uint32_t const uk = (u >> k) - 128, vk = (v >> k) - 128;
	uint32_t const u1 = (uk >> 8) & (umask >> k), v1 = (vk >> 8) & (vmask >> k);
	uint32_t const pw = (32u << t->width) >> k, ph = (32u << t->height) >> k;
	if (__builtin_expect(u1 + 1 < pw && v1 + 1 < ph, 1)) {
		const uint32_t* const top = t->level[k] + (v1 * pw) + u1;
		const uint32_t* const below = top + pw;
		if (!(param & TP_ALPHA_TEST) || !(((top[0] ^ top[1]) | (top[0] ^ below[0]) | (top[0] ^ below[1])) >> 24)) {
			return pixelBilinear(top, below, uk & 255, vk & 255);
		}
	}
	return pixelOf(texLevel(t, k, u, v, umask, vmask, param));
}

// The texel at a pixel past level 0 (texFetch): from the two levels either side of its level of detail
// (lodFor), up to the last decoded. Supermodel blends the two by the level's fraction; here only the
// middle half of it blends (twice as steeply), the quarters either side taking the nearer level alone,
// which saves the second level's texels at half the pixels and looks the same.
static inline Pixel texMip(const struct Tex* t, uint32_t u, uint32_t v, uint32_t umask,
		uint32_t vmask, float lod, uint32_t param) {
	int k = t->decoded;
	int g = 0;
	if (lod < (float) k) {
		k = (int) lod;
		g = (int) ((lod - (float) k) * 512.0f) - 128;  // (the fraction, 0 to 512, less a quarter)
		if (g >= 256) {
			k++;
			g = 0;
		}
	}
	Pixel const a = texPixel(t, k, u, v, umask, vmask, param);
	return g <= 0 ? a : pixelMix(a, texPixel(t, k + 1, u, v, umask, vmask, param), (uint32_t) g);
}

// The texel c with its polygon's detail texture (128 by 128, repeating 2, 4, 16 or 256 times as fast as
// the texture's own texels), blended in as the level of detail goes below 0, up to a half.
static __attribute__((noinline)) Pixel texMicro(Pixel c, const struct TriData* td, uint32_t u, uint32_t v,
		uint32_t bits) {
	float const f = ((float) bits * (1.0f / 4194304.0f)) - td->microK;  // (the level, below 0)
	if (!(f > 0.0f)) {
		return c;
	}
	float const g = f * 128.0f / (float) (1 << td->microMin);
	uint32_t const k = g < 128.0f ? (uint32_t) g : 128;  // (in 256ths)
	return pixelMix(c, texPixel(td->micro, 0, u << td->microShift, v << td->microShift, 127, 127,
		td->param & TP_ALPHA_TEST), k);
}

// The texel at the pixel, of w intz (1 over ooz): from the texture itself up close (a level of detail of 0 or
// less), else texMip
static inline Pixel texFetch(const struct Tex* t, float ooz, float intz, float uoz, float voz, uint32_t umask, uint32_t vmask,
		const struct TriData* td) {
	uint32_t const u = toU32(uoz * intz), v = toU32(voz * intz);
	uint32_t bits;
	memcpy(&bits, &ooz, sizeof(bits));
	float const lod = td->lodK - ((float) bits * (1.0f / 4194304.0f));
	if (!(lod > 0.0f)) {
		Pixel const c = texPixel(t, 0, u, v, umask, vmask, td->param);
		return __builtin_expect(td->micro != NULL, 0) ? texMicro(c, td, u, v, bits) : c;
	}
	return texMip(t, u, v, umask, vmask, lod, td->param);
}

// shaded, for a textured pixel, of w intz; only the colour of what it gives counts
static inline uint32_t shadedPixel(Pixel c, const struct TriData* td, Pixel fog, float in, int x, int y, float ooz, float intz) {
	if (__builtin_expect(td->spot != NULL || td->shine, 0)) {
		return shaded(pixelPack(c), td, in, x, y, ooz);
	}
	c = pixelScaleImm(c, toInt(in));
	if (td->fog) {
		uint32_t const k = fogAt(td, intz);
		c = pixelMix(c, fog, k);
	}
	return pixelPack(c);
}

// A solid polygon's span, by its depth alone: where it is the nearest so far, it is noted as that
static void spanDepth(uint32_t* fb, int y, int x0, int x1, const float* s, const float* d, const struct TriData* td) {
	(void) fb;
	float* const zrow = zb + y * FB_W;
	uint16_t* const who = nearest + y * FB_W;
	uint16_t const id = td->id;
	float z = s[0];
	float const dz = d[0];
	for (int x = x0; x < x1; x++) {
		bool const near = z <= zrow[x];
		zrow[x] = near ? z : zrow[x];
		who[x] = near ? id : who[x];
		z += dz;
	}
}

// ...and the pixels it kept, once every triangle's depth is in
static void spanSolid(uint32_t* fb, int y, int x0, int x1, const float* s, const float* d, const struct TriData* td) {
	uint32_t* const row = fb + y * FB_W;
	const uint16_t* const who = nearest + y * FB_W;
	uint16_t* const ids = smoothing ? triOf + y * FB_W : NULL;
	float in = s[1], ooz = s[2];
	for (int x = x0; x < x1; x++) {
		if (who[x] == td->id) {
			row[x] = 0xff000000 | (shaded(td->color, td, in, x, y, ooz) & 0xffffff);
			if (ids) {
				ids[x] = td->id;
			}
		}
		in += d[1];
		ooz += d[2];
	}
}

// Whether a translucent polygon draws a pixel of alpha fa (0 to 255): one that isn't solid only on its half
// of a checkerboard, and none under a 32nd (mixRow)
static inline bool onHalf(uint32_t fa, const struct TriData* td, int x, int y) {
	if (fa >= 0xff) {
		return true;
	}
	return fa >= 8 && ((x + y + 1) & 1) == td->half;
}

// A translucent polygon's span, of pixels x0 to before x1
static inline void mixes(int y, int x0, int x1) {
	mixed[y].first = (int16_t) (x0 < mixed[y].first ? x0 : mixed[y].first);
	mixed[y].last = (int16_t) (x1 > mixed[y].last + 1 ? x1 - 1 : mixed[y].last);
}

static void spanSolidTrans(uint32_t* fb, int y, int x0, int x1, const float* s, const float* d, const struct TriData* td) {
	uint32_t* const row = fb + y * FB_W;
	float* const zrow = zb + y * FB_W;
	uint16_t* const ids = smoothing ? triOf + y * FB_W : NULL;
	float z = s[0], in = s[1], ooz = s[2];
	int const trans = (td->transparency << 3) | (td->transparency >> 2);
	mixes(y, x0, x1);
	for (int x = x0; x < x1; x++) {
		if (z <= zrow[x]) {
			uint32_t const fa = trans != 0xff ? shineAlpha(td, (uint32_t) trans, x, y) : 0xff;
			if (onHalf(fa, td, x, y)) {
				row[x] = (shaded(td->color, td, in, x, y, ooz) & 0xffffff) | fa << 24;
				zrow[x] = z;
				nearest[y * FB_W + x] = 0;
				if (ids) {
					ids[x] = td->id;
				}
			}
		}
		in += d[1];
		ooz += d[2];
		z += d[0];
	}
}

// The textured spans' kinds (MAME's draw_scanline_tex, _tex_colormod, _tex_contour and _tex_alpha).
enum { TEX_PLAIN, TEX_COLORMOD, TEX_CONTOUR, TEX_ALPHA };

static inline void spanTex(uint32_t* fb, int y, int x0, int x1, const float* s, const float* d, const struct TriData* td,
		int kind) {
	uint32_t* const row = fb + y * FB_W;
	float* const zrow = zb + y * FB_W;
	uint16_t* const ids = smoothing ? triOf + y * FB_W : NULL;
	const struct Tex* const t = td->texture;
	uint16_t* const who = nearest + y * FB_W;
	bool const waited = kind == TEX_PLAIN || kind == TEX_COLORMOD;  // (its depth is in: spanDepth)
	float z = s[0], ooz = s[1], uoz = s[2], voz = s[3], in = s[4];
	uint32_t const umask = (((td->param & TP_MIRROR_U) ? 64u : 32u) << t->width) - 1;
	uint32_t const vmask = (((td->param & TP_MIRROR_V) ? 64u : 32u) << t->height) - 1;
	Pixel const color = pixelOf(td->color), fog = pixelOf(td->fogRB | td->fogG);
	for (int x = x0; x < x1; x++) {
		if (waited ? who[x] == td->id : z <= zrow[x]) {
			float const intz = 1.0f / ooz;
			Pixel const tx = texFetch(t, ooz, intz, uoz, voz, umask, vmask, td);
			switch (kind) {
			case TEX_PLAIN:
				row[x] = 0xff000000 | (shadedPixel(tx, td, fog, in, x, y, ooz, intz) & 0xffffff);
				if (ids) {
					ids[x] = td->id;
				}
				break;
			case TEX_COLORMOD:
				row[x] = 0xff000000 | (shadedPixel(pixelScaleBy(tx, color), td, fog, in, x, y, ooz, intz) & 0xffffff);
				if (ids) {
					ids[x] = td->id;
				}
				break;
			case TEX_CONTOUR: {
				// (drawn solid from an eighth of cover on: Supermodel's reading; MAME takes 248 of 255)
				if (pixelAlpha(tx) >= 32) {
					row[x] = 0xff000000 | (shadedPixel(pixelScaleBy(tx, color), td, fog, in, x, y, ooz, intz) & 0xffffff);
					zrow[x] = z;
					who[x] = 0;
					if (ids) {
						ids[x] = td->id;
					}
				}
				break;
			}
			default: {
				// the texel's alpha times the polygon's transparency in 32nds (Supermodel's; MAME leaves
				// out the polygon's, which drew a tinted glass layer solid). The texel's alpha only with a
				// translucency mode bit or contour (Supermodel's; MAME's takes it always, and a polygon
				// translucent by its transparency alone had its texture's clear texels drawn as holes: a
				// floor of tiles became a grid of dots)
				uint32_t const ta = (td->param & (TP_TEX_ALPHA | TP_ALPHA_TEST)) ? pixelAlpha(tx) : 0xff;
				uint32_t fa = (ta * (uint32_t) td->transparency) >> 5;
				if (fa >= 8) {
					fa = fa < 0xff ? shineAlpha(td, fa, x, y) : fa;
					if (onHalf(fa, td, x, y)) {
						uint32_t const c = shadedPixel((td->param & TP_COLOR_MOD) ? pixelScaleBy(tx, color) : tx, td, fog, in, x, y, ooz, intz);
						row[x] = (c & 0xffffff) | fa << 24;
						zrow[x] = z;
						who[x] = 0;
						if (ids) {
							ids[x] = td->id;
						}
					}
				}
				break;
			}
			}
		}
		ooz += d[1];
		uoz += d[2];
		voz += d[3];
		in += d[4];
		z += d[0];
	}
}

// A solid textured span's own pixels (those spanDepth left it), or a cut-out or translucent one's in front of what's drawn
// (a span's pixels are apart, so none hides another), worked out in three passes over up to BATCH of them: which they are, with their interpolated values; then, four at a time, all that comes of
// those alone (Work); then their texels and colours. Pixel by pixel each is one long chain, from a
// division to the frame buffer, of which a processor has room for little more than one at once.
// What each pixel gets is just what spanTex gives it.
enum { BATCH = 64 };

struct Batch {
	float ooz[BATCH], uoz[BATCH], voz[BATCH], in[BATCH];
	uint32_t u[BATCH], v[BATCH];  // the place in the texture (texLevel's)
	int32_t level[BATCH], blend[BATCH];  // the level of detail's, and how much of the next is mixed in (texMip)
	int32_t light[BATCH];  // (shaded's scale)
	uint32_t fog[BATCH];  // (fogAt)
	float z[BATCH];  // (a cut-out's)
	uint16_t x[BATCH];
};

// One pixel's work, as texFetch, texMip and shadedPixel have it
static void workOne(struct Batch* b, int i, const struct TriData* td, int decoded) {
	float const intz = 1.0f / b->ooz[i];
	uint32_t bits;
	memcpy(&bits, &b->ooz[i], sizeof(bits));
	float const lod = td->lodK - ((float) bits * (1.0f / 4194304.0f));
	int k = 0, g = 0;
	if (lod > 0.0f) {
		k = decoded;
		if (lod < (float) k) {
			k = (int) lod;
			g = (int) ((lod - (float) k) * 512.0f) - 128;
			if (g >= 256) {
				k++;
				g = 0;
			}
		}
	}
	b->u[i] = toU32(b->uoz[i] * intz);
	b->v[i] = toU32(b->voz[i] * intz);
	b->level[i] = k;
	b->blend[i] = g;
	b->light[i] = toInt(b->in[i]);
	b->fog[i] = td->fog ? fogAt(td, intz) : 0;
}

#if defined(__SSE2__)
static inline __m128i pick(__m128i mask, __m128i a, __m128i b) {
	return _mm_or_si128(_mm_and_si128(mask, a), _mm_andnot_si128(mask, b));
}

// Four pixels' work; false where one's values are past what the vector conversions take (workOne's then)
static inline bool workFour(struct Batch* b, int i, const struct TriData* td, int decoded) {
	__m128 const one = _mm_set1_ps(1.0f), zero = _mm_setzero_ps(), far = _mm_set1_ps(2147483648.0f);
	__m128 const ooz = _mm_loadu_ps(b->ooz + i), intz = _mm_div_ps(one, ooz);
	__m128 const u = _mm_mul_ps(_mm_loadu_ps(b->uoz + i), intz), v = _mm_mul_ps(_mm_loadu_ps(b->voz + i), intz);
	__m128 const sign = _mm_set1_ps(-0.0f);
	__m128 const good = _mm_and_ps(_mm_cmpgt_ps(ooz, zero), _mm_and_ps(_mm_cmplt_ps(_mm_andnot_ps(sign, u), far),
		_mm_cmplt_ps(_mm_andnot_ps(sign, v), far)));
	if (_mm_movemask_ps(good) != 15) {
		return false;
	}
	_mm_storeu_si128((__m128i*) (b->u + i), _mm_cvttps_epi32(u));
	_mm_storeu_si128((__m128i*) (b->v + i), _mm_cvttps_epi32(v));
	__m128 const lod = _mm_sub_ps(_mm_set1_ps(td->lodK),
		_mm_mul_ps(_mm_cvtepi32_ps(_mm_castps_si128(ooz)), _mm_set1_ps(1.0f / 4194304.0f)));
	__m128i const last = _mm_set1_epi32(decoded);
	__m128i const some = _mm_castps_si128(_mm_cmpgt_ps(lod, zero));
	__m128i const within = _mm_castps_si128(_mm_cmplt_ps(lod, _mm_cvtepi32_ps(last)));
	__m128i const whole = _mm_cvttps_epi32(lod);
	__m128i const part = _mm_sub_epi32(_mm_cvttps_epi32(_mm_mul_ps(_mm_sub_ps(lod, _mm_cvtepi32_ps(whole)),
		_mm_set1_ps(512.0f))), _mm_set1_epi32(128));
	__m128i const next = _mm_cmpgt_epi32(part, _mm_set1_epi32(255));
	_mm_storeu_si128((__m128i*) (b->level + i), _mm_and_si128(some, pick(within, _mm_sub_epi32(whole, next), last)));
	_mm_storeu_si128((__m128i*) (b->blend + i), _mm_and_si128(_mm_and_si128(some, within), _mm_andnot_si128(next, part)));
	_mm_storeu_si128((__m128i*) (b->light + i), _mm_cvttps_epi32(_mm_loadu_ps(b->in + i)));
	if (td->fog) {
		__m128 f = _mm_add_ps(_mm_set1_ps(td->fogStart), _mm_mul_ps(intz, _mm_set1_ps(td->fogDensity)));
		f = _mm_min_ps(_mm_max_ps(f, zero), one);  // (a NaN is 0)
		__m128 const k = _mm_add_ps(_mm_mul_ps(f, _mm_set1_ps(td->fogScale)), _mm_set1_ps(0.5f));
		_mm_storeu_si128((__m128i*) (b->fog + i), _mm_cvttps_epi32(_mm_min_ps(k, _mm_set1_ps(256.0f))));
	}
	return true;
}
#elif defined(__ARM_NEON) && defined(__aarch64__)
static inline bool workFour(struct Batch* b, int i, const struct TriData* td, int decoded) {
	float32x4_t const one = vdupq_n_f32(1.0f), zero = vdupq_n_f32(0.0f), far = vdupq_n_f32(2147483648.0f);
	float32x4_t const ooz = vld1q_f32(b->ooz + i), intz = vdivq_f32(one, ooz);
	float32x4_t const u = vmulq_f32(vld1q_f32(b->uoz + i), intz), v = vmulq_f32(vld1q_f32(b->voz + i), intz);
	uint32x4_t const good = vandq_u32(vcgtq_f32(ooz, zero), vandq_u32(vcaltq_f32(u, far), vcaltq_f32(v, far)));
	if (vminvq_u32(good) == 0) {
		return false;
	}
	vst1q_u32(b->u + i, vreinterpretq_u32_s32(vcvtq_s32_f32(u)));
	vst1q_u32(b->v + i, vreinterpretq_u32_s32(vcvtq_s32_f32(v)));
	float32x4_t const lod = vsubq_f32(vdupq_n_f32(td->lodK),
		vmulq_f32(vcvtq_f32_u32(vreinterpretq_u32_f32(ooz)), vdupq_n_f32(1.0f / 4194304.0f)));
	int32x4_t const last = vdupq_n_s32(decoded);
	uint32x4_t const some = vcgtq_f32(lod, zero), within = vcltq_f32(lod, vcvtq_f32_s32(last));
	int32x4_t const whole = vcvtq_s32_f32(lod);
	int32x4_t const part = vsubq_s32(vcvtq_s32_f32(vmulq_f32(vsubq_f32(lod, vcvtq_f32_s32(whole)), vdupq_n_f32(512.0f))),
		vdupq_n_s32(128));
	uint32x4_t const next = vcgtq_s32(part, vdupq_n_s32(255));
	int32x4_t const some1 = vreinterpretq_s32_u32(some);
	vst1q_s32(b->level + i, vandq_s32(some1, vbslq_s32(within, vsubq_s32(whole, vreinterpretq_s32_u32(next)), last)));
	vst1q_s32(b->blend + i, vandq_s32(vandq_s32(some1, vreinterpretq_s32_u32(within)), vbicq_s32(part, vreinterpretq_s32_u32(next))));
	// (toInt's INT32_MIN for what is out of range)
	float32x4_t const in = vld1q_f32(b->in + i);
	vst1q_s32(b->light + i, vbslq_s32(vcltq_f32(in, far), vcvtq_s32_f32(in), vdupq_n_s32(INT32_MIN)));
	if (td->fog) {
		float32x4_t f = vaddq_f32(vdupq_n_f32(td->fogStart), vmulq_f32(intz, vdupq_n_f32(td->fogDensity)));
		f = vminnmq_f32(vmaxnmq_f32(f, zero), one);  // (a NaN is 0)
		float32x4_t const k = vaddq_f32(vmulq_f32(f, vdupq_n_f32(td->fogScale)), vdupq_n_f32(0.5f));
		vst1q_u32(b->fog + i, vcvtq_u32_f32(vminnmq_f32(k, vdupq_n_f32(256.0f))));
	}
	return true;
}
#else
static inline bool workFour(struct Batch* b, int i, const struct TriData* td, int decoded) {
	(void) b, (void) i, (void) td, (void) decoded;
	return false;
}
#endif

static inline void spanBatch(uint32_t* fb, int y, int x0, int x1, const float* s, const float* d, const struct TriData* td,
		int kind) {
	uint32_t* const row = fb + y * FB_W;
	uint16_t* const ids = smoothing ? triOf + y * FB_W : NULL;
	uint16_t* const who = nearest + y * FB_W;
	float* const zrow = zb + y * FB_W;
	const struct Tex* const t = td->texture;
	uint32_t const umask = (((td->param & TP_MIRROR_U) ? 64u : 32u) << t->width) - 1;
	uint32_t const vmask = (((td->param & TP_MIRROR_V) ? 64u : 32u) << t->height) - 1;
	uint32_t const param = td->param;
	uint16_t const id = td->id;
	bool const fogged = td->fog;
	bool const cut = kind == TEX_CONTOUR || kind == TEX_ALPHA;  // (its depth goes in here, by its texels)
	bool const texelAlpha = (param & (TP_TEX_ALPHA | TP_ALPHA_TEST)) != 0;
	// (a translucent polygon's pixels off its half of the checkerboard are drawn only where solid: not worked
	// out where none can be, the polygon being translucent itself or its texture without a solid texel)
	bool const every = kind != TEX_ALPHA || (td->transparency >= 32 && (!texelAlpha || t->solid));
	int const decoded = t->decoded;
	Pixel const color = pixelOf(td->color), fog = pixelOf(td->fogRB | td->fogG);
	float z = s[0], ooz = s[1], uoz = s[2], voz = s[3], in = s[4];
	struct Batch b;
	for (int x = x0; x < x1;) {
		int n = 0;
		for (; x < x1 && n < BATCH; x++) {
			// (written every time, kept where the pixel is its own: no branch to guess)
			b.ooz[n] = ooz;
			b.uoz[n] = uoz;
			b.voz[n] = voz;
			b.in[n] = in;
			b.x[n] = (uint16_t) x;
			if (cut) {
				b.z[n] = z;
				n += (z <= zrow[x]) & (every | (((x + y + 1) & 1) == td->half));
				z += d[0];
			} else {
				n += who[x] == id;
			}
			ooz += d[1];
			uoz += d[2];
			voz += d[3];
			in += d[4];
		}
		int i = 0;
		for (; i + 4 <= n; i += 4) {
			if (__builtin_expect(!workFour(&b, i, td, decoded), 0)) {
				for (int j = i; j < i + 4; j++) {
					workOne(&b, j, td, decoded);
				}
			}
		}
		for (; i < n; i++) {
			workOne(&b, i, td, decoded);
		}
		for (i = 0; i < n; i++) {
			Pixel c = texPixel(t, b.level[i], b.u[i], b.v[i], umask, vmask, param);
			if (b.blend[i] > 0) {
				c = pixelMix(c, texPixel(t, b.level[i] + 1, b.u[i], b.v[i], umask, vmask, param), (uint32_t) b.blend[i]);
			}
			uint32_t fa = 0xff;
			if (cut) {
				if (kind == TEX_CONTOUR) {
					if (pixelAlpha(c) < 32) {
						continue;  // (spanTex's, before the colour)
					}
				} else {
					fa = ((texelAlpha ? pixelAlpha(c) : 0xff) * (uint32_t) td->transparency) >> 5;
					if (!onHalf(fa, td, b.x[i], y)) {
						continue;
					}
				}
				zrow[b.x[i]] = b.z[i];
				who[b.x[i]] = 0;
				if (ids) {
					ids[b.x[i]] = id;
				}
			}
			if (kind == TEX_ALPHA ? (param & TP_COLOR_MOD) != 0 : kind != TEX_PLAIN) {
				c = pixelScaleBy(c, color);
			}
			c = pixelScaleImm(c, b.light[i]);
			if (fogged) {
				c = pixelMix(c, fog, b.fog[i]);
			}
			row[b.x[i]] = (pixelPack(c) & 0xffffff) | fa << 24;
		}
		if (ids && !cut) {
			for (i = 0; i < n; i++) {
				ids[b.x[i]] = id;
			}
		}
	}
}

// Whether a triangle's pixels take nothing spanBatch leaves out: a spotlight, a highlight or a detail texture
static inline bool batches(const struct TriData* td) {
	return !td->spot && !td->shine && !td->micro;
}

static void spanTexPlain(uint32_t* fb, int y, int x0, int x1, const float* s, const float* d, const struct TriData* td) {
	if (batches(td)) {
		spanBatch(fb, y, x0, x1, s, d, td, TEX_PLAIN);
	} else {
		spanTex(fb, y, x0, x1, s, d, td, TEX_PLAIN);
	}
}

static void spanTexColormod(uint32_t* fb, int y, int x0, int x1, const float* s, const float* d, const struct TriData* td) {
	if (batches(td)) {
		spanBatch(fb, y, x0, x1, s, d, td, TEX_COLORMOD);
	} else {
		spanTex(fb, y, x0, x1, s, d, td, TEX_COLORMOD);
	}
}

static void spanTexContour(uint32_t* fb, int y, int x0, int x1, const float* s, const float* d, const struct TriData* td) {
	if (batches(td)) {
		spanBatch(fb, y, x0, x1, s, d, td, TEX_CONTOUR);
	} else {
		spanTex(fb, y, x0, x1, s, d, td, TEX_CONTOUR);
	}
}

static void spanTexAlpha(uint32_t* fb, int y, int x0, int x1, const float* s, const float* d, const struct TriData* td) {
	mixes(y, x0, x1);
	if (batches(td)) {
		spanBatch(fb, y, x0, x1, s, d, td, TEX_ALPHA);
	} else {
		spanTex(fb, y, x0, x1, s, d, td, TEX_ALPHA);
	}
}

// The triangles' textures decoded (and the triangles counted), before any is drawn, so that bands on
// two threads only read them.
static void texturesFor(const uint16_t* places, int count) {
	for (int i = 0; i < count; i++) {
		struct Tri* const t = &tris[places[i]];
		// (the rows as renderTriangle finds them, so a band can pass over the triangles that miss it)
		const struct ClipVertex *v1 = &t->v[0], *v2 = &t->v[1], *v3 = &t->v[2], *s;
		if (v2->y < v1->y) {
			s = v1, v1 = v2, v2 = s;
		}
		if (v3->y < v2->y) {
			s = v2, v2 = v3, v3 = s;
			if (v2->y < v1->y) {
				v1 = v2;
			}
		}
		t->top = roundCoordinate(v1->y);
		t->bottom = roundCoordinate(v3->y);
		t->tex = t->microTex = NULL;
		if (t->param & TP_TEXTURE) {
			uint32_t const x = t->texture;
			// the levels its pixels reach (one past the deepest, at its corners' smallest 1/w: a pixel's
			// is between its corners'), and one more for any rounding
			float ooz = INFINITY;
			for (int c = 0; c < 3; c++) {
				float const o = 1.0f / t->v[c].w;
				ooz = o < ooz ? o : ooz;
			}
			uint32_t bits;
			memcpy(&bits, &ooz, sizeof(bits));
			float const lod = t->lodK - ((float) bits * (1.0f / 4194304.0f));
			int const k = lod > 0.0f ? (lod < 16.0f ? (int) lod + 2 : 16) : 0;
			t->tex = getTexture(w.r, (x >> M3_TEX_PAGE) & 1, (x >> M3_TEX_X) & 63, (x >> M3_TEX_Y) & 31,
				(x >> M3_TEX_WIDTH) & 7, (x >> M3_TEX_HEIGHT) & 7,
				(int) (((x >> M3_TEX_FORMAT) & 7) + ((x >> M3_TEX_CONTOUR) & 1) * 7 + ((x >> M3_TEX_INVERT) & 1) * 16), k);
			if (!t->tex) {
				continue;
			}
			if (t->micro) {
				// (one of eight in the top left of the other sheet, in the texture's own format)
				uint32_t const id = t->micro & 7;
				t->microTex = getTexture(w.r, ((x >> M3_TEX_PAGE) & 1) ^ 1, (id & 2) * 2, ((id & 1) * 4) + ((id & 4) * 2), 2, 2,
					(int) (((x >> M3_TEX_FORMAT) & 7) + ((x >> M3_TEX_CONTOUR) & 1) * 7 + ((x >> M3_TEX_INVERT) & 1) * 16), 0);
			}
		}
		model3Real3dTriangles++;
	}
}

// Whether a triangle waits to be drawn until every one's depth is in: a solid one, whose pixels don't depend
// on its texture
static inline bool waits(const struct Tri* tri) {
	return !tri->clear && !((tri->param & TP_TEXTURE) && (tri->param & TP_ALPHA_TEST));
}

// A waiting triangle's depth
static void depthTri(const struct Tri* tri, const struct Rows* rows) {
	if ((tri->param & TP_TEXTURE) && !tri->tex) {
		return;
	}
	struct TriData const d = {.id = (uint16_t) (tri - tris) + 1};
	struct RVtx v[3];
	for (int i = 0; i < 3; i++) {
		v[i].x = tri->v[i].x;
		v[i].y = tri->v[i].y;
		v[i].p[0] = tri->v[i].w * tri->depth;
	}
	renderTriangle(NULL, 1, &v[0], &v[1], &v[2], spanDepth, &d, rows);
}

static void drawTri(uint32_t* fb, const struct Tri* tri, const struct Rows* rows) {
	bool const alpha = tri->clear;
	struct RVtx v[3];
	const struct Tex* const texture = tri->tex;
	if ((tri->param & TP_TEXTURE) && !texture) {
		return;
	}
	const struct Port* const port = tri->port >= 0 && w.ports[tri->port].spot ? &w.ports[tri->port] : NULL;
	bool const fog = anyFog(tri);
	struct TriData d = {texture, tri->color, tri->param, tri->transparency, fog,
		tri->fogStart, tri->fogDensity, tri->fogI * 256.0f, tri->fogColor & 0xff00ff,
		tri->fogColor & 0xff00,
		// (the spotlight's light only on a lit polygon, its fog only with fog)
		port && ((port->spotColor && port->spotExtent > 0.0f && (tri->param & TP_LIT)) || (port->spotFog && fog)) ? port : NULL,
		tri->lodK, tri->half, tri->shine, tri->shineK, 0.0f, 0.0f, 0.0f, tri->microTex,
		1 << ((tri->micro >> 4) & 3), (int) ((tri->micro >> 4) & 3), tri->microK, (uint16_t) (tri - tris) + 1};
	if (tri->shine && tri->shine < 5) {
		const struct ClipVertex *const a = &tri->v[0], *const b = &tri->v[1], *const c = &tri->v[2];
		float const bx = b->x - a->x, by = b->y - a->y, cx = c->x - a->x, cy = c->y - a->y;
		float const det = (bx * cy) - (cx * by), bk = b->p[3] - a->p[3], ck = c->p[3] - a->p[3];
		if (fabsf(det) >= 0.00001f) {
			d.shineX = ((bk * cy) - (ck * by)) / det;
			d.shineY = ((ck * bx) - (bk * cx)) / det;
		}
		d.shine0 = a->p[3] - (a->x * d.shineX) - (a->y * d.shineY);
	}
	if (tri->param & TP_TEXTURE) {
		for (int i = 0; i < 3; i++) {
			v[i].x = tri->v[i].x;
			v[i].y = tri->v[i].y;
			v[i].p[0] = tri->v[i].w * tri->depth;
			v[i].p[1] = 1.0f / tri->v[i].w;
			v[i].p[2] = tri->v[i].p[0];
			v[i].p[3] = tri->v[i].p[1];
			v[i].p[4] = tri->v[i].p[2];
		}
		SpanFn const fn = alpha ? spanTexAlpha : (tri->param & TP_ALPHA_TEST) ? spanTexContour :
			(tri->param & TP_COLOR_MOD) ? spanTexColormod : spanTexPlain;
		renderTriangle(fb, 5, &v[0], &v[1], &v[2], fn, &d, rows);
	} else {
		for (int i = 0; i < 3; i++) {
			v[i].x = tri->v[i].x;
			v[i].y = tri->v[i].y;
			v[i].p[0] = tri->v[i].w * tri->depth;
			v[i].p[1] = tri->v[i].p[2];
			v[i].p[2] = 1.0f / tri->v[i].w;
		}
		// (1/w carried only for fog)
		renderTriangle(fb, d.fog || d.spot ? 3 : 2, &v[0], &v[1], &v[2], alpha ? spanSolidTrans : spanSolid, &d, rows);
	}
}

// ---- For a GPU renderer: the triangles as corners, in the order they are drawn

static struct Model3Scene* scene;
static bool listNew, anyList;  // a display list made since the last field, and since power-on
// The last display list as the GPU will have it (only the 3D's part and the texture RAM), until the field that
// shows it: one that ends in the vertical blank, after its field was taken, is the next field's.
static struct Model3Scene next;

static void addCorners(const struct Tri* tri) {
	bool const alpha = tri->clear;
	if (next.cornerCount + 3 > next.cornerSpace) {
		uint32_t const space = next.cornerSpace ? next.cornerSpace * 2 : 3 * 4096;
		struct Model3Corner* const more = realloc(next.corners, sizeof(*more) * space);
		if (!more) {
			return;
		}
		next.corners = more;
		next.cornerSpace = space;
	}
	uint32_t kind;
	if (tri->param & TP_TEXTURE) {
		kind = alpha ? M3_KIND_TEX_ALPHA : (tri->param & TP_ALPHA_TEST) ? M3_KIND_CONTOUR :
			(tri->param & TP_COLOR_MOD) ? M3_KIND_COLORMOD : M3_KIND_TEX;
	} else {
		kind = alpha ? M3_KIND_SOLID_TRANS : M3_KIND_SOLID;
	}
	uint32_t const tex = tri->texture | ((tri->param & TP_MIRROR_U) ? 1u << M3_TEX_MIRROR_U : 0) |
		((tri->param & TP_MIRROR_V) ? 1u << M3_TEX_MIRROR_V : 0) |
		((tri->param & (TP_TEX_ALPHA | TP_ALPHA_TEST)) ? 1u << M3_TEX_ALPHA : 0);
	// (the spotlight as drawTri takes it)
	const struct Port* const p = tri->port >= 0 && w.ports[tri->port].spot ? &w.ports[tri->port] : NULL;
	struct Sides sides;
	sidesOf(&sides, tri);
	uint32_t const steep = (uint32_t) sides.steep << M3_KIND_STEEP;
	uint32_t spot = 0;
	if (p) {
		if (p->spotColor && p->spotExtent > 0.0f && (tri->param & TP_LIT)) {
			spot |= 8u | p->spotColor;
		}
		if (p->spotFog && anyFog(tri)) {
			spot |= 16u;
		}
	}
	for (int i = 0; i < 3; i++) {
		const struct ClipVertex* const v = &tri->v[i];
		float side[3];
		for (int k = 0; k < 3; k++) {
			side[k] = sideFrom(&sides, k, v->x, v->y);
		}
		struct Model3Corner* const c = &next.corners[next.cornerCount++];
		*c = (struct Model3Corner) {v->x, v->y, side[0], side[1], v->w * tri->depth, 1.0f / v->w, v->p[0], v->p[1],
			v->p[2], v->p[3], tri->shineK, side[2],
			{tex, kind | (uint32_t) tri->shine << M3_KIND_SHINE | tri->micro << M3_KIND_MICRO |
				steep | (uint32_t) tri->half << M3_KIND_HALF | ((tri->param & TP_ALPHA_TEST) ? 1u << M3_KIND_CUT : 0) |
				((tri->param & TP_CLAMP_U) ? 1u << M3_KIND_CLAMP_U : 0) | ((tri->param & TP_CLAMP_V) ? 1u << M3_KIND_CLAMP_V : 0),
				 tri->color & 0xffffff, (uint32_t) tri->transparency}, tri->fogStart,
			tri->fogDensity, tri->fogI, tri->fogColor, spot, 0, 0, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, tri->lodK, tri->microK};
		if (spot) {
			c->spotX = p->spotX, c->spotY = p->spotY, c->spotW = p->spotW, c->spotH = p->spotH;
			c->spotStart = p->spotStart, c->spotExtent = p->spotExtent, c->spotFog = p->spotFog;
			memcpy(&c->zPerW, &p->zPerW, sizeof(float));
		}
	}
	model3Real3dTriangles++;
}

static void toScene(const struct M3Real3D* r) {
	for (uint64_t dirty = texDirty; dirty; dirty &= dirty - 1) {
		int const i = __builtin_ctzll(dirty), page = i >> 5, band = i & 31;
		size_t const at = (size_t) band * 32 * 2048;
		memcpy(next.texture[page] + at, r->texture[page] + at, sizeof(uint16_t) * 32 * 2048);
	}
	next.textureDirty |= texDirty;
	texDirty = 0;
	next.cornerCount = 0;
	for (int pri = 0; pri < MODEL3_PASSES; pri++) {
		next.start[pri] = next.cornerCount;
		for (int t = w.triIndex[pri]; t < w.triIndex[pri + 1]; t++) {
			addCorners(&tris[order[t]]);
		}
	}
	next.start[MODEL3_PASSES] = next.cornerCount;
	listNew = anyList = true;
}

void model3Real3dScene(struct Model3Scene* s) {
	model3Real3dWait();
	drawnAsIs = false;
	scene = s;
	texDirty = ~0ull;
	listNew = anyList = false;
	if (s) {
		s->textureDirty = ~0ull;
		s->cornerCount = 0;
		memset(s->start, 0, sizeof(s->start));
	}
}

void model3Real3dField(struct Model3Scene* s) {
	s->polys = listNew ? M3_POLYS_NEW : anyList ? M3_POLYS_AGAIN : M3_POLYS_NONE;
	if (listNew) {
		struct Model3Corner* const corners = s->corners;
		uint32_t const space = s->cornerSpace;
		s->corners = next.corners, s->cornerSpace = next.cornerSpace, s->cornerCount = next.cornerCount;
		next.corners = corners, next.cornerSpace = space, next.cornerCount = 0;
		memcpy(s->start, next.start, sizeof(s->start));
		s->smoothing = next.smoothing;
		s->exact = next.exact;
		s->fill = next.fill;
		s->fillX = next.fillX, s->fillY = next.fillY, s->fillW = next.fillW, s->fillH = next.fillH;
		for (uint64_t bands = next.textureDirty; bands; bands &= bands - 1) {
			int const i = __builtin_ctzll(bands), page = i >> 5, band = i & 31;
			size_t const at = (size_t) band * 32 * 2048;
			memcpy(s->texture[page] + at, next.texture[page] + at, sizeof(uint16_t) * 32 * 2048);
		}
		s->textureDirty |= next.textureDirty;
		next.textureDirty = 0;
	}
	listNew = false;
}

// ---- The display list's end (MAME's real3d_display_list_end)

static void traverse(struct M3Real3D* r);
static void drawRows(struct M3Real3D* r, const struct Rows* rows);
static void drawBands(void);
// With the drawing thread and four cores or more, the rows are drawn in bands on it, on two more
// (MDL_THREAD_DRAW2 and 3: the sound's leaves most of its core free) and by the board when it waits for the
// drawing. rowsOpen: the bands can be taken; drawEnded: the drawing thread's job is over (both under
// bandLock, with bandCond).
static bool twoBands, threeBands;
enum { BANDS = 24 };   // (FB_H / BANDS rows each: small enough that none waits long for a slow core's last)
static atomic_int bandNext, mixNext;
static int bandsDone, mixedDone;
static bool rowsOpen, drawEnded;
static struct M3Real3D* drawn;   // the Real3D the bands draw

// A helping thread's part of a picture, one job: chunks of models while there are some, then the bands, until
// helpEnded (under bandLock)
static bool helpEnded;
static void helpDraw(int share) {
	pthread_mutex_lock(&bandLock);
	while (!rowsOpen && !helpEnded) {
		if (!takeChunk(share)) {
			pthread_cond_wait(&bandCond, &bandLock);
		}
	}
	bool const open = rowsOpen;
	pthread_mutex_unlock(&bandLock);
	if (open) {
		drawBands();
	}
}

static void helpFirst(void) {
	helpDraw(1);
}

static void helpSecond(void) {
	helpDraw(3);
}

static void endHelp(void) {
	pthread_mutex_lock(&bandLock);
	helpEnded = true;
	pthread_cond_broadcast(&bandCond);
	pthread_mutex_unlock(&bandLock);
	mdlThreadWait(MDL_THREAD_DRAW2);
	if (threeBands) {
		mdlThreadWait(MDL_THREAD_DRAW3);
	}
}

// ---- The drawing on a thread of its own (model3Real3dThread)

// With the thread, the walk reads a copy of the display list's, culling and polygon RAM, made at the
// list's end from the 64 KB pages written since the last copy (model3Real3dWritten), while the board
// runs on and writes the RAM again. Everything else the drawing touches (the texture sheets and the
// textures decoded from them, the frame buffer, the triangle count) the board leaves alone until it has
// waited for it (model3Real3dWait). Not state: the copy is whole again after a load.
static bool threaded;
static struct M3Real3D* drawing;   // the Real3D being drawn on the thread, or NULL
static struct {
	uint32_t displayList[0x100000 / 4];
	uint32_t culling[0x400000 / 4];
	uint32_t polygon[0x400000 / 4];
} copy;
static uint64_t dirty[3] = {~0ull, ~0ull, ~0ull};   // displayList (16 pages), culling, polygon (64 each)

void model3Real3dWritten(int ram, uint32_t word) {
	dirty[ram] |= 1ull << (word >> 14 & 63);
	drawnAsIs = false;
}

static bool drawingNow(void) {
	return drawing != NULL;
}

void model3Real3dWait(void) {
	if (drawing) {
		if (twoBands) {
			// (the board, idle until the drawing is done, makes chunks of models and draws bands too)
			pthread_mutex_lock(&bandLock);
			while (!rowsOpen && !drawEnded) {
				if (!takeChunk(2)) {
					pthread_cond_wait(&bandCond, &bandLock);
				}
			}
			bool const open = rowsOpen;
			pthread_mutex_unlock(&bandLock);
			if (open) {
				drawBands();
			}
		}
		mdlThreadWait(MDL_THREAD_DRAW);
		drawing = NULL;
	}
	for (int i = 0; i < vromQueued; i++) {
		struct TexSource const s = {NULL, 0, vromQueue[i].address};
		upload(vromQueue[i].r, vromQueue[i].header, &s);
	}
	vromQueued = 0;
}

static void drawJob(void) {
	traverse(drawing);
	pthread_mutex_lock(&bandLock);
	drawEnded = true;
	pthread_cond_broadcast(&bandCond);
	pthread_mutex_unlock(&bandLock);
}

bool model3Real3dThread(bool on) {
	model3Real3dWait();
	if (on) {
		threaded = mdlThreadStart(MDL_THREAD_DRAW);
	} else {
		mdlThreadStop(MDL_THREAD_DRAW);
		threaded = false;
	}
	twoBands = threaded && sysconf(_SC_NPROCESSORS_ONLN) >= 4 && mdlThreadStart(MDL_THREAD_DRAW2);
	if (!twoBands) {
		mdlThreadStop(MDL_THREAD_DRAW2);
	}
	threeBands = twoBands && mdlThreadStart(MDL_THREAD_DRAW3);
	if (!threeBands) {
		mdlThreadStop(MDL_THREAD_DRAW3);
	}
	dirty[0] = dirty[1] = dirty[2] = ~0ull;
	drawnAsIs = false;
	return threaded;
}

static void copyDirty(uint32_t* to, const uint32_t* from, uint64_t* bits, size_t words) {
	size_t const pages = words >> 14;
	uint64_t d = *bits & (pages >= 64 ? ~0ull : (1ull << pages) - 1);
	*bits = 0;
	for (; d; d &= d - 1) {
		size_t const at = (size_t) __builtin_ctzll(d) << 14;
		memcpy(to + at, from + at, (size_t) 4 << 14);
	}
}

// Some games end each display list twice, with nothing written between: the second would draw the same
// again, and is left out. Others end another before the last was shown (nothing has waited for it): the
// last is dropped where it is, as the new one is drawn from nothing in its place.
void model3Real3dRender(struct M3Real3D* r, bool below) {
	if (drawnAsIs && r->textureFifoPos == 0 && below == sunBelow) {
		return;
	}
	if (drawing) {
		atomic_store_explicit(&givenUp, true, memory_order_relaxed);
	}
	model3Real3dWait();
	atomic_store_explicit(&givenUp, false, memory_order_relaxed);
	sunBelow = below;
	uint32_t i = 0;
	while (i < r->textureFifoPos) {
		uint32_t const length = r->textureFifo[i] / 2 + 2;
		if (i + 1 < r->textureFifoPos) {
			uint32_t const start = i + 2;
			struct TexSource const s = {r->textureFifo + start, start < 0x100000 / 4 ? 0x100000 / 4 - start : 0, 0};
			upload(r, r->textureFifo[i + 1], &s);
		}
		i += length;
	}
	r->textureFifoPos = 0;
	drawnAsIs = true;
	if (threaded) {
		copyDirty(copy.displayList, r->displayList, &dirty[0], sizeof(copy.displayList) / 4);
		copyDirty(copy.culling, r->culling, &dirty[1], sizeof(copy.culling) / 4);
		copyDirty(copy.polygon, r->polygon, &dirty[2], sizeof(copy.polygon) / 4);
		w.displayList = copy.displayList;
		w.culling = copy.culling;
		w.polygon = copy.polygon;
		drawing = r;
		pthread_mutex_lock(&bandLock);
		drawEnded = false;
		pthread_mutex_unlock(&bandLock);
		mdlThreadRun(MDL_THREAD_DRAW, drawJob);
		return;
	}
	w.displayList = r->displayList;
	w.culling = r->culling;
	w.polygon = r->polygon;
	traverse(r);
}

// The fog layer the Real3D puts under its triangles, at its mixer (as Supermodel reads it): a
// viewport's scroll fog, its fog color (times its fog ambient) over the layers behind by its scroll fog
// value, word 32's low byte. The highest value of the first priority with any is taken, if some viewport
// of that fog color has fog (a density, a start or a scroll attenuation). Without it, the lowest fog
// ambient of the first priority's fogged viewports darkens the layers behind (black, by 1 less it).
// The rectangle and premultiplied color, its cover in the top byte (0: no layer).
static uint32_t fillFor(int* rect) {
	const struct Port* pick = NULL;
	for (int pri = 0; pri < 4 && !pick; pri++) {
		for (int i = 0; i < w.portCount; i++) {
			const struct Port* const p = &w.ports[i];
			if (p->pri == pri && p->scrollFog > 0 && (!pick || p->scrollFog > pick->scrollFog)) {
				pick = p;
			}
		}
	}
	if (pick) {
		for (int i = 0; i < w.portCount; i++) {
			const struct Port* const p = &w.ports[i];
			if (p->fogColor == pick->fogColor && (p->fogDensity > 0.0f || p->fogStart > 0.0f || p->scrollAtt > 0)) {
				uint32_t const a = pick->scrollFog, amb = p->fogAmbient;
				uint32_t c = a << 24;
				for (int k = 0; k < 24; k += 8) {
					uint32_t const ch = (((pick->fogColor >> k) & 0xff) * amb + 127) / 255;
					c |= ((ch * a + 127) / 255) << k;
				}
				rect[0] = pick->x, rect[1] = pick->y, rect[2] = pick->width, rect[3] = pick->height;
				return c;
			}
		}
	}
	// (no scroll fog: the ambient's darkening)
	const struct Port* dark = NULL;
	for (int pri = 0; pri < 4; pri++) {
		bool any = false;
		for (int i = 0; i < w.portCount; i++) {
			const struct Port* const p = &w.ports[i];
			if (p->pri != pri) {
				continue;
			}
			any = true;
			if (p->scrollFog == 0 && (p->fogDensity > 0.0f || p->fogStart > 0.0f) && p->fogAmbient < 255 &&
					(!dark || p->fogAmbient < dark->fogAmbient)) {
				dark = p;
			}
		}
		if (any || dark) {
			break;
		}
	}
	if (dark) {
		rect[0] = dark->x, rect[1] = dark->y, rect[2] = dark->width, rect[3] = dark->height;
		return (uint32_t) (255 - dark->fogAmbient) << 24;
	}
	return 0;
}

// The Real3D draws a translucent polygon on half of a checkerboard (header word 6's bit 17 says which), and its
// output filter blends each pixel with its neighbours, which hold what is behind it (Supermodel's reading; MAME
// sorts them back to front and blends each over the frame buffer). So a row of the frame buffer from the
// pixels drawn (premultiplied, its cover in the top byte):
// - a translucent pixel goes over the average of its four neighbours;
// - or, with a translucent one among those (a polygon on the other half), the two are mixed, solid;
// - any other with two or more translucent neighbours is behind them, and goes under their average.
// Under it all is the fog layer (fill, in rect), where nothing is drawn.
struct Mix {
	uint32_t c[4];  // blue, green, red and the cover (or a translucent pixel's alpha), summed
	uint32_t n;
};

static inline void addMix(struct Mix* m, uint32_t c) {
	for (int k = 0; k < 4; k++) {
		m->c[k] += (c >> (k * 8)) & 0xff;
	}
	m->n++;
}

static uint32_t mixOver(const struct Mix* over, const struct Mix* under) {
	uint32_t const on = over->n, un = under->n ? under->n : 1, a = (over->c[3] + (on >> 1)) / on;
	uint32_t o = 0;
	for (int k = 0; k < 4; k++) {
		uint32_t const f = k < 3 ? (over->c[k] + (on >> 1)) / on : 255, b = (under->c[k] + (un >> 1)) / un;
		o |= ((f * a + b * (255 - a) + 127) / 255) << (k * 8);
	}
	return o;
}

// The average of four colors, and one over another by a (0 to 255), as mixOver's: two channels at a time, none
// reaching 2^16. (x + 1 + (x >> 8)) >> 8 is x / 255 for every x below 65535.
static inline uint32_t average4(const uint32_t* c) {
	uint32_t const rb = (c[0] & 0xff00ff) + (c[1] & 0xff00ff) + (c[2] & 0xff00ff) + (c[3] & 0xff00ff) + 0x20002;
	uint32_t const ag = (c[0] >> 8 & 0xff00ff) + (c[1] >> 8 & 0xff00ff) + (c[2] >> 8 & 0xff00ff) +
		(c[3] >> 8 & 0xff00ff) + 0x20002;
	return (rb >> 2 & 0xff00ff) | (ag >> 2 & 0xff00ff) << 8;
}

static inline uint32_t overSolid(uint32_t f, uint32_t b) {
	uint32_t const a = f >> 24, j = 255 - a;
	uint32_t const rb = ((f & 0xff00ff) * a) + ((b & 0xff00ff) * j) + 0x7f007f;
	uint32_t const g = ((f >> 8 & 0xff) * a) + ((b >> 8 & 0xff) * j) + 0x7f;
	return 0xff000000 | (((rb + 0x10001 + (rb >> 8 & 0xff00ff)) >> 8) & 0xff00ff) | (((g + 1 + (g >> 8)) >> 8) << 8);
}

// In place: up is the row above as it was drawn, and what it returns is this one's
// up and down are the rows above and below as they were drawn; the row as it was is given back, in place where
// nothing is mixed in it, or else copied to saved (two rows, taken in turn).
static const uint32_t* mixRow(uint32_t* fb, int y, const uint32_t* up, const uint32_t* down, uint32_t (*saved)[FB_W],
		const int* rect, uint32_t fill) {
	uint32_t* const to = fb + y * FB_W;
	// (the part with a translucent pixel on it or beside it)
	int first = mixed[y].first - 1, last = mixed[y].last + 1;
	for (int ny = y > 0 ? y - 1 : 1; ny < FB_H && ny <= y + 1; ny += 2) {
		first = mixed[ny].first < first ? mixed[ny].first : first;
		last = mixed[ny].last > last ? mixed[ny].last : last;
	}
	first = first > 0 ? first : 0;
	last = last < FB_W ? last : FB_W - 1;
	if (!smoothing && !fill && first > last) {
		return to;
	}
	uint32_t* const row = saved[y & 1];
	memcpy(row, to, sizeof(*to) * FB_W);
	for (int x = fill ? 0 : first; x < (fill ? FB_W : last + 1); x++) {
#define SOLID(c, px, py) ((c) >> 24 ? (c) : (px) >= rect[0] && (px) < rect[0] + rect[2] && (py) >= rect[1] && \
	(py) < rect[1] + rect[3] ? fill : 0)
#define CLEAR(c) ((c) >> 24 != 0 && (c) >> 24 != 255)
		uint32_t const c = row[x];
		if (x < first || x > last) {
			to[x] = SOLID(c, x, y);
			continue;
		}
		uint32_t const next[4] = {x > 0 ? row[x - 1] : 0, x + 1 < FB_W ? row[x + 1] : 0, y > 0 ? up[x] : 0,
			y + 1 < FB_H ? down[x] : 0};
		bool const clear = CLEAR(c);
		// (nearly every pixel: its neighbours all solid, or it solid and they all translucent)
		if ((next[0] & next[1] & next[2] & next[3]) >> 24 == 255) {
			to[x] = clear ? overSolid(c, average4(next)) : SOLID(c, x, y);
			continue;
		}
		if (c >> 24 == 255 && CLEAR(next[0]) && CLEAR(next[1]) && CLEAR(next[2]) && CLEAR(next[3])) {
			to[x] = overSolid(average4(next), c);
			continue;
		}
		int const clears = CLEAR(next[0]) + CLEAR(next[1]) + CLEAR(next[2]) + CLEAR(next[3]);
		if (!clear && clears < 2) {
			to[x] = SOLID(c, x, y);
			continue;
		}
		struct Mix over = {{0}, 0}, under = {{0}, 0};
		for (int k = 0; k < 4; k++) {
			int const nx = x + (k == 0 ? -1 : k == 1 ? 1 : 0), ny = y + (k == 2 ? -1 : k == 3 ? 1 : 0);
			if (nx < 0 || nx >= FB_W || ny < 0 || ny >= FB_H) {
				continue;
			}
			if (CLEAR(next[k])) {
				addMix(&over, next[k]);
			} else if (clear && !clears) {
				addMix(&under, SOLID(next[k], nx, ny));
			}
		}
		if (!clear) {
			addMix(&under, SOLID(c, x, y));
			to[x] = mixOver(&over, &under);
		} else if (!clears) {
			addMix(&over, c);
			to[x] = mixOver(&over, &under);
		} else {
			// (each by its alpha and what the other leaves, in 510ths)
			uint32_t const n = over.n, na = over.c[3] / n, ca = c >> 24;
			bool const first = ((x + y + 1) & 1) == 0;
			uint32_t const wn = first ? na + 255 - ca : 510 - (ca + 255 - na);
			uint32_t o = 0xff000000;
			for (int k = 0; k < 3; k++) {
				o |= ((((c >> (k * 8)) & 0xff) * (510 - wn) + over.c[k] / n * wn + 255) / 510) << (k * 8);
			}
			to[x] = o;
		}
#undef SOLID
#undef CLEAR
	}
	return row;
}

// a with n 62nds of b in it, of all four channels: the colors are times their alpha (nothing is 0), as mixRow
// leaves them for the layers behind, so an edge against nothing lets those through
static inline uint32_t blendEdge(uint32_t a, uint32_t b, uint32_t n) {
	uint32_t const w = ((n * 1057) + 128) >> 8, j = 256 - w;  // (n 62nds in 256ths, to the nearest)
	uint32_t const rb = ((((a & 0xff00ff) * j) + ((b & 0xff00ff) * w) + 0x800080) >> 8) & 0xff00ff;
	uint32_t const ag = (((a >> 8 & 0xff00ff) * j) + ((b >> 8 & 0xff00ff) * w) + 0x800080) & 0xff00ff00;
	return rb | ag;
}

// A row's codes
static void edgesOf(uint8_t* to, int y) {
	const uint16_t* const id = triOf + y * FB_W;
	const uint16_t *const up = y > 0 ? id - FB_W : id, *const down = y + 1 < FB_H ? id + FB_W : id;
	uint8_t differs[FB_W + 8] = {0};
	for (int x = 1; x < FB_W - 1; x++) {
		differs[x] = (uint8_t) ((id[x] != id[x - 1]) | (id[x] != id[x + 1]) | (id[x] != up[x]) | (id[x] != down[x]));
	}
	differs[0] = differs[FB_W - 1] = 1;
	memset(to, 0, FB_W);
	for (int x = 0; x < FB_W; x += 8) {
		uint64_t any;
		memcpy(&any, differs + x, 8);
		for (int k = x; any && k < x + 8 && k < FB_W; k++) {
			if (differs[k] && id[k]) {
				struct Tri* const t = &tris[id[k] - 1];
				struct Sides* const sides = &sidesFor[id[k] - 1];
				if (!t->sided) {
					sidesOf(sides, t);
					t->sided = 1;
				}
				to[k] = edgeAt(sides, k, y);
			}
		}
	}
}

// The edges in a row, once it is mixed; up, row and the one below as they were drawn. A pixel whose edge is under
// half a pixel off is only partly its polygon's, the rest its neighbour's that way; one half a pixel or more off
// is the neighbour's, partly. None beside a translucent pixel, in any of the eight (Supermodel's reading).
static void smoothRow(uint32_t* fb, int y, const uint32_t* up, const uint32_t* row, const int* rect, uint32_t fill) {
	static uint8_t codes[3][FB_W];
	if (y == 0) {
		edgesOf(codes[0], 0);
	}
	if (y + 1 < FB_H) {
		edgesOf(codes[(y + 1) % 3], y + 1);
	}
	static uint32_t const none[FB_W];
	static uint8_t const noEdge[FB_W];
	uint32_t* const to = fb + y * FB_W;
	const uint32_t* const down = y + 1 < FB_H ? to + FB_W : none;
	const uint8_t* const e = codes[y % 3];
	const uint8_t *const eu = y > 0 ? codes[(y + 2) % 3] : noEdge, *const ed = y + 1 < FB_H ? codes[(y + 1) % 3] : noEdge;
	up = up ? up : none;
#define CLEAR(c) ((c) >> 24 != 0 && (c) >> 24 != 255)
#define SOLID(c, px, py) ((c) >> 24 ? (c) : fill && (px) >= rect[0] && (px) < rect[0] + rect[2] && (py) >= rect[1] && \
	(py) < rect[1] + rect[3] ? fill : 0)
	for (int x = 0; x < FB_W; x++) {
		if (!(x & 7) && x + 8 <= FB_W) {
			uint64_t a, b, c;
			memcpy(&a, e + x, 8);
			memcpy(&b, eu + x, 8);
			memcpy(&c, ed + x, 8);
			if (!(a | b | c) && !(x > 0 && e[x - 1]) && !(x + 8 < FB_W && e[x + 8])) {
				x += 7;
				continue;
			}
		}
		uint8_t const el = x > 0 ? e[x - 1] : 0, er = x + 1 < FB_W ? e[x + 1] : 0;
		// (the ones whose edge is this way, half a pixel or more off)
#define TOWARD(c, way) ((c) >> 6 == (way) && ((c) & 63) > 1 + EDGE_ONE / 2)
		bool const own = e[x] && (e[x] & 63) < 1 + EDGE_ONE / 2;
		bool const l = TOWARD(el, 1), r = TOWARD(er, 0), u = TOWARD(eu[x], 3), d = TOWARD(ed[x], 2);
		if (!own && !l && !r && !u && !d) {
			continue;
		}
		bool beside = false;
		for (int k = x > 0 ? x - 1 : 0; k <= x + 1 && k < FB_W; k++) {
			beside |= CLEAR(up[k]) || CLEAR(row[k]) || CLEAR(down[k]);
		}
		if (beside) {
			continue;
		}
		uint32_t o = to[x];
		if (own) {
			int const way = e[x] >> 6, nx = x + (way == 0 ? -1 : way == 1 ? 1 : 0), ny = y + (way == 2 ? -1 : way == 3 ? 1 : 0);
			if (nx >= 0 && nx < FB_W && ny >= 0 && ny < FB_H) {
				uint32_t const n = way < 2 ? row[nx] : way == 2 ? up[x] : down[x];
				o = blendEdge(o, SOLID(n, nx, ny), (uint32_t) (1 + EDGE_ONE / 2 - (e[x] & 63)));
			}
		}
#define PART(c) ((uint32_t) ((c) & 63) - 1 - EDGE_ONE / 2)
		o = l ? blendEdge(o, row[x - 1], PART(el)) : o;
		o = r ? blendEdge(o, row[x + 1], PART(er)) : o;
		o = u ? blendEdge(o, up[x], PART(eu[x])) : o;
		o = d ? blendEdge(o, down[x], PART(ed[x])) : o;
		to[x] = o;
#undef PART
#undef TOWARD
	}
#undef SOLID
#undef CLEAR
}

// What the rows are mixed with: the fog layer and its rectangle; and, in bands, the rows on either side of each
// band's top as they were drawn, as the bands beside each other mix theirs at the same time
static struct {
	int rect[4];
	uint32_t fill;
	bool shared;
	uint32_t beside[BANDS][2][FB_W];
} mixing;

// Rows top to before bottom mixed, with the row above and the row at bottom as they were drawn
static void mixRows(uint32_t* fb, int top, int bottom, const uint32_t* up, const uint32_t* below) {
	uint32_t saved[2][FB_W];
	for (int y = top; y < bottom; y++) {
		const uint32_t* const down = y + 1 < bottom ? fb + (y + 1) * FB_W : below;
		const uint32_t* const row = mixRow(fb, y, up, down, saved, mixing.rect, mixing.fill);
		if (smoothing) {
			smoothRow(fb, y, up, row, mixing.rect, mixing.fill);
		}
		up = row;
	}
}

// The display list walked and drawn: into the frame buffer, or into the scene for the GPU
static void traverse(struct M3Real3D* r) {
	if (!scene) {
		memset(r->fb, 0, sizeof(r->fb));
		if (smoothing) {
			memset(triOf, 0, sizeof(triOf));
		}
		for (int y = 0; y < FB_H; y++) {
			mixed[y].first = FB_W, mixed[y].last = -1;
		}
	}
	w.r = r;
	w.triCount = 0;
	memset(w.stack[0], 0, sizeof(Matrix));
	for (int k = 0; k < 4; k++) {
		w.stack[0][k][k] = 1.0f;
	}
	w.stackPtr = 0;
	w.listDepth = 0;
	w.nodes = 0;
	w.portCount = 0;
	memset(w.priorityTris, 0, sizeof(w.priorityTris));
	memset(w.ordered, 0, sizeof(w.ordered));
	filling = 0;
	chunks[0].count = 0;
	atomic_store(&trisTaken, 0);
	for (int i = 0; i < SHARES; i++) {
		shares[i] = (struct Sink) {.list = shareList[i]};
	}
	alone = (struct Sink) {.list = order};
	sharing = twoBands;
	if (sharing) {
		pthread_mutex_lock(&bandLock);
		helpEnded = false;
		pthread_mutex_unlock(&bandLock);
		mdlThreadRun(MDL_THREAD_DRAW2, helpFirst);
		if (threeBands) {
			mdlThreadRun(MDL_THREAD_DRAW3, helpSecond);
		}
	}
	for (int pri = 0; pri < 4; pri++) {
		drawViewport(pri, 0x800000, 0);
	}
	if (sharing) {
		joinChunks();
	}
	int first = 0;
	for (int pri = 0; pri < 4; pri++) {
		int const count = w.priorityTris[pri];
		w.triIndex[pri * 2] = first;
		w.triIndex[(pri * 2) + 1] = first + (w.ordered[pri] ? inOrder(&order[first], count) : count);
		first += count;
	}
	w.triIndex[MODEL3_PASSES] = w.triCount;
	if (dropped()) {
		if (sharing) {
			endHelp();
		}
		return;
	}
	int* const rect = mixing.rect;
	memset(rect, 0, sizeof(mixing.rect));
	uint32_t const layer = mixing.fill = fillFor(rect);
	bool const shared = twoBands && !smoothing;  // (the mixing in bands too)
	if (scene) {
		next.smoothing = smoothing;
		next.exact = exact;
		next.fill = layer;
		next.fillX = rect[0], next.fillY = rect[1], next.fillW = rect[2], next.fillH = rect[3];
		if (sharing) {
			endHelp();
		}
		toScene(r);
		return;
	}
	texturesFor(order, w.triCount);
	drawn = r;
	if (twoBands) {
		atomic_store(&bandNext, 0);
		pthread_mutex_lock(&bandLock);
		bandsDone = mixedDone = 0;
		mixing.shared = shared;
		rowsOpen = true;
		pthread_cond_broadcast(&bandCond);
		pthread_mutex_unlock(&bandLock);
		drawBands();
		endHelp();
		pthread_mutex_lock(&bandLock);
		while ((shared ? mixedDone : bandsDone) < BANDS) {
			pthread_cond_wait(&bandCond, &bandLock);
		}
		rowsOpen = false;
		pthread_mutex_unlock(&bandLock);
	} else {
		drawRows(r, &(struct Rows) {0, FB_H});
	}
	if (dropped()) {
		return;
	}
	if (!shared) {
		mixRows(r->fb, 0, FB_H, NULL, NULL);
	}
}

// The triangles by priority, on a band's rows (each priority on a cleared z buffer). The solid ones first only
// leave their depth, and which is nearest at each pixel; then those are drawn, each pixel once, however many
// were behind it. The rest are drawn in their turn, as whether they cover a pixel is up to their texture. The
// picture is the same as with each drawn in its turn.
static void drawRows(struct M3Real3D* r, const struct Rows* rows) {
	int const taken = atomic_load_explicit(&trisTaken, memory_order_relaxed);
	int const used = taken < TRI_BUFFER ? taken : TRI_BUFFER - 1;
	for (int pri = 0; pri < MODEL3_PASSES; pri++) {
		int const ti = w.triIndex[pri], count = w.triIndex[pri + 1] - ti;
		if (count > 0) {
			for (int32_t y = rows->top; y < rows->bottom; y++) {
				for (int k = 0; k < FB_W; k++) {
					zb[y * FB_W + k] = 10000000000.0f;
				}
				memset(nearest + y * FB_W, 0, sizeof(uint16_t) * FB_W);
			}
			// (a triangle wholly above or below the band draws nothing in it)
			for (int t = 0; t < count; t++) {
				const struct Tri* const tri = &tris[order[ti + t]];
				if (tri->top < rows->bottom && tri->bottom > rows->top) {
					if (waits(tri)) {
						depthTri(tri, rows);
					} else {
						drawTri(r->fb, tri, rows);
					}
				}
			}
			// (the triangles with a pixel left)
			uint64_t left[(TRI_BUFFER / 64) + 1];
			memset(left, 0, sizeof(uint64_t) * ((size_t) (used >> 6) + 1));
			for (int32_t y = rows->top; y < rows->bottom; y++) {
				uint32_t last = 0;
				for (int k = 0; k < FB_W; k++) {
					uint32_t const id = nearest[y * FB_W + k];
					if (id != last && id) {
						uint32_t const t = id - 1;
						left[t >> 6] |= 1ull << (t & 63);
					}
					last = id;
				}
			}
			for (int i = 0; i <= used >> 6; i++) {
				for (uint64_t bits = left[i]; bits; bits &= bits - 1) {
					drawTri(r->fb, &tris[(i * 64) + __builtin_ctzll(bits)], rows);
				}
			}
		}
	}
}

// The bands: FB_H / BANDS rows each, top to bottom, taken in turn by whichever of the drawing thread,
// the second one and a board waiting for the drawing (model3Real3dWait) comes for the next. Each row is
// drawn alone (its own z buffer row), so the frame buffer is the same whoever draws which.
static void drawBands(void) {
	enum { ROWS = FB_H / BANDS };
	for (;;) {
		int const band = atomic_fetch_add(&bandNext, 1);
		if (band >= BANDS) {
			break;
		}
		if (!dropped()) {
			drawRows(drawn, &(struct Rows) {band * ROWS, (band + 1) * ROWS});
		}
		pthread_mutex_lock(&bandLock);
		if (++bandsDone == BANDS) {
			if (mixing.shared) {
				for (int i = 1; i < BANDS; i++) {
					memcpy(mixing.beside[i], drawn->fb + (i * ROWS - 1) * FB_W, sizeof(mixing.beside[i]));
				}
				atomic_store(&mixNext, 0);
			}
			pthread_cond_broadcast(&bandCond);
		}
		pthread_mutex_unlock(&bandLock);
	}
	pthread_mutex_lock(&bandLock);
	bool const shared = mixing.shared;
	while (shared && bandsDone < BANDS) {
		pthread_cond_wait(&bandCond, &bandLock);
	}
	pthread_mutex_unlock(&bandLock);
	while (shared) {
		int const band = atomic_fetch_add(&mixNext, 1);
		if (band >= BANDS) {
			break;
		}
		if (!dropped()) {
			mixRows(drawn->fb, band * ROWS, (band + 1) * ROWS, band ? mixing.beside[band][0] : NULL,
				band + 1 < BANDS ? mixing.beside[band + 1][1] : NULL);
		}
		pthread_mutex_lock(&bandLock);
		if (++mixedDone == BANDS) {
			pthread_cond_broadcast(&bandCond);
		}
		pthread_mutex_unlock(&bandLock);
	}
}

void model3Real3dRedraw(struct M3Real3D* r, bool below) {
	model3Real3dWait();
	sunBelow = below;
	dirty[0] = dirty[1] = dirty[2] = ~0ull;
	drawnAsIs = false;
	if (scene) {
		w.displayList = r->displayList;
		w.culling = r->culling;
		w.polygon = r->polygon;
		uint64_t const triangles = model3Real3dTriangles;
		traverse(r);
		model3Real3dTriangles = triangles;
	}
}

// ---- Power

void model3Real3dPower(int boardStep) {
	model3Real3dWait();
	for (int b = 0; b < 256; b++) {
		normal[b] = (float) (int8_t) b / 127.0f;
		shade[b] = ((2.0f * (float) (int8_t) b) + 1.0f) / 255.0f;
	}
	step = boardStep;
	model3Real3dTriangles = 0;
	listNew = anyList = false;
	dirty[0] = dirty[1] = dirty[2] = ~0ull;
	model3Real3dLoaded();
	const struct MdlRegionData* const r3 = &mdlGame.region[MDL_REGION_USER3];
	const struct MdlRegionData* const r4 = &mdlGame.region[MDL_REGION_USER4];
	vrom1 = r3->data;
	vrom1Size = r3->data ? r3->size : 0;
	vrom2 = r4->data;
	vrom2Size = r4->data ? r4->size : 0;
	vromStart = vrom1Size <= 0x1000000 ? 0x1000000 : 0;
	memset(bounds, 0, sizeof(bounds));
}
