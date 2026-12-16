/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Follows MAME 0.289's model3_v.cpp (BSD-3-Clause; copyright R. Belmont, Ville Linde); see
 * LICENSES/BSD-3-Clause-MAME.txt. */

#include "model3video.h"
#include "mdl.h"

#include <string.h>

enum { W = MDL_VIDEO_WIDTH, H = MDL_VIDEO_HEIGHT, CHARS4 = 31744, CHARS8 = 15872 };

static inline uint32_t le16(const uint8_t* p) {
	return (uint32_t) (p[0] | p[1] << 8);
}

static inline uint32_t le32(const uint8_t* p) {
	return (uint32_t) p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}

// A layer's pen at a point of its 512x512 map (MAME's tilemap pixmap): its 8x8 tile's entry, then the
// character's pixel in its colour. 4-bit characters are 32 bytes, a row's eight pixels in a
// little-endian word, two to a byte (the first high); 8-bit ones 64 bytes, a row's in two words.
static uint32_t layerPen(const struct M3Tilegen* t, int layer, bool depth4, unsigned px, unsigned py) {
	unsigned const ti = (py >> 3) * 64 + (px >> 3);
	uint32_t const e = le16(t->tileRam + 0x2000 * layer + ((ti * 2) ^ 2));
	unsigned const x = px & 7, y = py & 7;
	if (depth4) {
		unsigned const tile = (((e << 1) & 0x7ffe) | ((e >> 15) & 1)) % CHARS4;
		uint8_t const b = t->charRam[tile * 32 + y * 4 + ((x >> 1) ^ 3)];
		return ((e & 0x7ff0) >> 4) * 16 + ((x & 1) ? b & 15 : b >> 4);
	}
	unsigned const tile = (e & 0x3fff) % CHARS8;
	return ((e & 0x7f00) >> 8) * 256 + t->charRam[tile * 64 + y * 8 + (x ^ 3)];
}

static inline uint32_t pal5(uint32_t v) {
	v &= 31;
	return v << 3 | v >> 2;
}

// MAME's draw_layer: a layer's rows each scrolled across by their row scroll, and shown only in the
// 32-pixel spans their row mask has (the layers in pairs, the second of each with the mask inverted),
// where the palette's colour isn't transparent.
static void drawLayer(const struct M3Tilegen* t, uint32_t* out, int layer, unsigned sx, unsigned sy) {
	bool const depth4 = t->layerPriority & (0x10u << layer);
	unsigned iy = sy;
	for (int y = 0; y < H; y++, iy++) {
		uint32_t* dst = out + y * W;
		int rowscroll = (int) (le16(t->charRam + 0xf6000 + 2 * (layer * 0x200 + y)) & 0x7fff);
		if (rowscroll & 0x100) {
			rowscroll |= ~0x1ff;
		}
		uint32_t rowmask = (le32(t->charRam + 0xf7000 + 4 * (y & 0x1ff)) >> ((layer & 2) ? 0 : 16)) & 0xffff;
		if (layer & 1) {
			rowmask ^= 0xffff;
		}
		unsigned iix = sx & 0x1ff;
		int rx1 = 0 - rowscroll * 2, rx2 = W - 1 - rowscroll * 2;
		if (rx1 < 0) {
			iix += (unsigned) -rx1;
			rx1 = 0;
		}
		if (rx2 > W - 1) {
			rx2 = W - 1;
		}
		for (int x = rx1; x <= rx2; x++, iix++) {
			if (rowmask & (1u << ((iix & 0x1ff) >> 5))) {
				uint32_t const pen = layerPen(t, layer, depth4, iix & 0x1ff, iy & 0x1ff);
				uint32_t const c = le16(t->palette + 4 * pen);
				if (!(c & 0x8000)) {
					dst[x] = pal5(c) << 16 | pal5(c >> 5) << 8 | pal5(c >> 10);
				}
			}
		}
	}
}

void model3VideoDraw(const struct M3Tilegen* t, const uint32_t* fb3d, uint32_t* out) {
	uint32_t data[4];
	for (int i = 0; i < 4; i++) {
		// each layer's word, little-endian, at 0xf1180060 + 4 * layer
		uint64_t const v = t->layerScroll[i >> 1] >> ((i & 1) ? 0 : 32);
		data[i] = __builtin_bswap32((uint32_t) v);
	}
	memset(out, 0, sizeof(uint32_t) * W * H);
	// under the 3D, then over it, in MAME's orders
	static const int under[4] = {3, 2, 1, 0}, over[4] = {3, 2, 0, 1};
	for (int i = 0; i < 4; i++) {
		int const l = under[i];
		if ((data[l] & 0x80000000) && !(t->layerPriority & (1u << l))) {
			drawLayer(t, out, l, data[l] & 0x1ff, (data[l] >> 16) & 0x1ff);
		}
	}
	// the 3D's pixels, where it drew (MAME's model3_renderer::draw)
	for (int i = 0; i < W * H; i++) {
		if (fb3d[i] & 0xff000000) {
			out[i] = fb3d[i] & 0xffffff;
		}
	}
	for (int i = 0; i < 4; i++) {
		int const l = over[i];
		if ((data[l] & 0x80000000) && (t->layerPriority & (1u << l))) {
			drawLayer(t, out, l, data[l] & 0x1ff, (data[l] >> 16) & 0x1ff);
		}
	}
}

void model3VideoLayers(const struct M3Tilegen* t, uint32_t* back, uint32_t* front) {
	uint32_t data[4];
	for (int i = 0; i < 4; i++) {
		uint64_t const v = t->layerScroll[i >> 1] >> ((i & 1) ? 0 : 32);
		data[i] = __builtin_bswap32((uint32_t) v);
	}
	memset(back, 0, sizeof(uint32_t) * W * H);
	for (int i = 0; i < W * H; i++) {
		front[i] = 0xff000000;
	}
	static const int under[4] = {3, 2, 1, 0}, over[4] = {3, 2, 0, 1};
	for (int i = 0; i < 4; i++) {
		int const l = under[i];
		if ((data[l] & 0x80000000) && !(t->layerPriority & (1u << l))) {
			drawLayer(t, back, l, data[l] & 0x1ff, (data[l] >> 16) & 0x1ff);
		}
	}
	for (int i = 0; i < 4; i++) {
		int const l = over[i];
		if ((data[l] & 0x80000000) && (t->layerPriority & (1u << l))) {
			drawLayer(t, front, l, data[l] & 0x1ff, (data[l] >> 16) & 0x1ff);
		}
	}
}
