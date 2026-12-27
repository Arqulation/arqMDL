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

// A layer's pens come from its 512x512 map (MAME's tilemap pixmap): its 8x8 tile's entry, then the
// character's pixel in its colour. 4-bit characters are 32 bytes, a row's eight pixels in a
// little-endian word, two to a byte (the first high); 8-bit ones 64 bytes, a row's in two words.

static inline uint32_t pal5(uint32_t v) {
	v &= 31;
	return v << 3 | v >> 2;
}

// Each palette entry's colour as the layers draw it (0xRRGGBB), or TRANSPARENT where its bit 15 is set:
// the entry's first 16 bits, of its 4 bytes (little-endian).
enum { PALETTE_ENTRIES = 0x20000 / 4, TRANSPARENT = 0x80000000u };
static uint32_t colours[PALETTE_ENTRIES];

static uint32_t colourOf(const struct M3Tilegen* t, uint32_t entry) {
	uint32_t const c = le16(t->palette + 4 * entry);
	return c & 0x8000 ? TRANSPARENT : pal5(c) << 16 | pal5(c >> 5) << 8 | pal5(c >> 10);
}

void model3VideoPaletteWritten(const struct M3Tilegen* t, uint32_t offset) {
	uint32_t const first = (offset & 0x1ffff) / 4;
	colours[first] = colourOf(t, first);
	colours[(first + 1) % PALETTE_ENTRIES] = colourOf(t, (first + 1) % PALETTE_ENTRIES);
}

void model3VideoPaletteAll(const struct M3Tilegen* t) {
	for (uint32_t i = 0; i < PALETTE_ENTRIES; i++) {
		colours[i] = colourOf(t, i);
	}
}

// After MAME's draw_layer: a layer scrolled by its register, down by bits 16-24 and left by bits 0-8,
// or left by a table's value for each row where bit 15 is set. It shows only in the 32-pixel spans
// its row mask has (the layers in pairs, the second of each with the mask inverted), where the
// palette's colour isn't transparent. Unlike MAME's, the row scroll is in single pixels, wraps, and
// needs its bit, and the mask is the screen's: it doesn't scroll with a layer, and its top bit is the
// leftmost span (docs/OPEN-QUESTIONS.md).
static void drawLayer(const struct M3Tilegen* t, uint32_t* out, int layer, uint32_t reg) {
	bool const depth4 = t->layerPriority & (0x10u << layer);
	bool const byRow = reg & 0x8000;
	unsigned iy = (reg >> 16) & 0x1ff;
	for (int y = 0; y < H; y++, iy++) {
		uint32_t* dst = out + y * W;
		uint32_t rowmask = (le32(t->charRam + 0xf7000 + 4 * (y & 0x1ff)) >> ((layer & 2) ? 0 : 16)) & 0xffff;
		if (layer & 1) {
			rowmask ^= 0xffff;
		}
		unsigned iix = (byRow ? le16(t->charRam + 0xf6000 + 2 * (layer * 0x200 + y)) : reg) & 0x1ff;
		// a tile's pixels at a time, or up to the end of the mask's 32-pixel span
		unsigned const py = iy & 0x1ff, cy = py & 7;
		const uint8_t* const map = t->tileRam + 0x2000 * layer + (py >> 3) * 128;
		// the last entry found to be clear all through this row (most of a layer is one such)
		uint32_t blank = ~0u;
		for (int x = 0; x < W;) {
			unsigned const px = iix & 0x1ff;
			int n = 8 - (int) (px & 7);
			if (n > 32 - (x & 31)) {
				n = 32 - (x & 31);
			}
			if (n > W - x) {
				n = W - x;
			}
			if (rowmask & (0x8000u >> (x >> 5))) {
				uint32_t const e = le16(map + (((px >> 3) * 2) ^ 2));
				if (e == blank) {
					x += n;
					iix += (unsigned) n;
					continue;
				}
				unsigned cx = px & 7;
				if (depth4) {
					unsigned const tile = (((e << 1) & 0x7ffe) | ((e >> 15) & 1)) % CHARS4;
					const uint8_t* const row = t->charRam + tile * 32 + cy * 4;
					uint32_t const base = ((e & 0x7ff0) >> 4) * 16;
					if (n == 8) {
						// a whole tile's row: its eight pens in a word, the first in the top bits; one pen
						// throughout is skipped where it's transparent, filled where it isn't
						uint32_t const word = le32(row);
						if (word == (word & 15) * 0x11111111u) {
							uint32_t const c = colours[base + (word & 15)];
							if (c != TRANSPARENT) {
								for (int k = 0; k < 8; k++) {
									dst[x + k] = c;
								}
							} else {
								blank = e;
							}
						} else {
							for (int k = 0; k < 8; k++) {
								uint32_t const c = colours[base + ((word >> (28 - 4 * k)) & 15)];
								if (c != TRANSPARENT) {
									dst[x + k] = c;
								}
							}
						}
					} else {
						for (int k = 0; k < n; k++, cx++) {
							uint8_t const b = row[(cx >> 1) ^ 3];
							uint32_t const c = colours[base + ((cx & 1) ? b & 15 : b >> 4)];
							if (c != TRANSPARENT) {
								dst[x + k] = c;
							}
						}
					}
				} else {
					unsigned const tile = (e & 0x3fff) % CHARS8;
					const uint8_t* const row = t->charRam + tile * 64 + cy * 8;
					uint32_t const base = ((e & 0x7f00) >> 8) * 256;
					uint32_t const w0 = le32(row), w1 = le32(row + 4);
					if (n == 8 && w0 == w1 && w0 == (w0 & 255) * 0x01010101u) {
						uint32_t const c = colours[base + (w0 & 255)];
						if (c != TRANSPARENT) {
							for (int k = 0; k < 8; k++) {
								dst[x + k] = c;
							}
						} else {
							blank = e;
						}
					} else {
						for (int k = 0; k < n; k++, cx++) {
							uint32_t const c = colours[base + row[cx ^ 3]];
							if (c != TRANSPARENT) {
								dst[x + k] = c;
							}
						}
					}
				}
			}
			x += n;
			iix += (unsigned) n;
		}
	}
}

void model3VideoMix(const uint32_t* restrict fb3d, const uint32_t* restrict back, const uint32_t* restrict front,
		uint32_t* restrict out) {
	enum { RUN = 16 };
	_Static_assert(W % RUN == 0, "a row is whole runs");
	for (int i = 0; i < W * H; i += RUN) {
		// (most runs have nothing in front and the 3D solid all through)
		uint32_t any = 0, cover = 0xffffffff;
		for (int k = 0; k < RUN; k++) {
			any |= front[i + k] ^ 0xff000000;
			cover &= fb3d[i + k];
		}
		if (!any && cover >> 24 == 255) {
			for (int k = 0; k < RUN; k++) {
				out[i + k] = fb3d[i + k] & 0xffffff;
			}
			continue;
		}
		for (int k = 0; k < RUN; k++) {
			uint32_t const f = front[i + k];
			out[i + k] = f != 0xff000000 ? f : model3Over(fb3d[i + k], back[i + k]);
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
			drawLayer(t, out, l, data[l]);
		}
	}
	// the 3D's pixels over them by their cover (model3video.h's model3Over)
	for (int i = 0; i < W * H; i++) {
		out[i] = model3Over(fb3d[i], out[i]);
	}
	for (int i = 0; i < 4; i++) {
		int const l = over[i];
		if ((data[l] & 0x80000000) && (t->layerPriority & (1u << l))) {
			drawLayer(t, out, l, data[l]);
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
			drawLayer(t, back, l, data[l]);
		}
	}
	for (int i = 0; i < 4; i++) {
		int const l = over[i];
		if ((data[l] & 0x80000000) && (t->layerPriority & (1u << l))) {
			drawLayer(t, front, l, data[l]);
		}
	}
}
