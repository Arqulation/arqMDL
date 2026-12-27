/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Model 3's picture: the tile generator's four 2D layers over and under the Real3D's 3D, as MAME 0.289's
// model3_v.cpp draws them (BSD-3-Clause; see LICENSES/BSD-3-Clause-MAME.txt). The Real3D's memory is
// here too; its drawing is model3real3d.c's.

#ifndef ARQ_MDL_MODEL3VIDEO_H
#define ARQ_MDL_MODEL3VIDEO_H

#include <stdint.h>

// The tile generator's memory as the PowerPC sees it (big-endian bytes): its character RAM (whose
// last 32 KB hold the row scrolls and row masks), the tile maps, the palette and its registers. Its
// words are little-endian ones in that order (the chip's own), as MAME's reads of them have it.
struct M3Tilegen {
	uint8_t charRam[0x100000];
	uint8_t tileRam[0x8000];
	uint8_t palette[0x20000];
	uint64_t reg0;
	uint32_t layerPriority;   // the 16 bits at 0xf1180020: each layer's depth (0x10 << layer: 4-bit) and
	                          // whether it is above the 3D (1 << layer)
	uint32_t modulate1, modulate2;
	uint64_t layerScroll[2];  // the four layers' enable and scroll, as written
};

// The Real3D's memory, its words stored as MAME stores them (byte-reversed from the bus).
struct M3Real3D {
	uint32_t displayList[0x100000 / 4];
	uint32_t culling[0x400000 / 4];
	uint32_t polygon[0x400000 / 4];
	uint32_t textureFifo[0x100000 / 4];
	uint32_t textureFifoPos;
	uint64_t status;     // the status register, which changes at each read
	uint32_t frames;     // display lists ended
	uint16_t texture[2][2048 * 1024];  // the two texture sheets
	uint64_t levels[2][32];  // the 32-texel tiles with smaller levels written for them: bit x of row y
	uint32_t fb[496 * 384];            // the 3D as last drawn: ARGB, alpha 0 where nothing was
};

// A 3D pixel over what is under it: the frame buffer keeps each pixel's color with its cover in the top
// byte (255 where an opaque polygon drew it, 0 where none did; a translucent polygon over a pixel no
// opaque one covered leaves its share of its color and of the cover), so what is under shows through by
// what is left, as Supermodel mixes its 3D over the tile layers.
static inline uint32_t model3Over(uint32_t fb, uint32_t under) {
	uint32_t const a = fb >> 24;
	if (a == 0xff) {
		return fb & 0xffffff;
	}
	if (a == 0) {
		return under & 0xffffff;
	}
	uint32_t o = 0;
	for (int s = 0; s < 24; s += 8) {
		uint32_t const v = ((fb >> s) & 0xff) + ((((under >> s) & 0xff) * (255 - a)) + 127) / 255;
		o |= (v > 255 ? 255 : v) << s;
	}
	return o;
}

// Draws the field into out (496x384, XRGB8888): the layers under the 3D, the Real3D's frame buffer
// (model3real3d.c), then the layers over it.
void model3VideoDraw(const struct M3Tilegen* t, const uint32_t* fb3d, uint32_t* out);
// The palette's colours as the layers draw them, kept from the palette: after a write to its bytes at
// offset (8 of them), or all of it (at power-on and after a state is loaded).
void model3VideoPaletteWritten(const struct M3Tilegen* t, uint32_t offset);
void model3VideoPaletteAll(const struct M3Tilegen* t);
// The layers alone, for a GPU renderer: those under the 3D into back (XRGB8888), those over it into front
// (0xff000000 where none is drawn).
void model3VideoLayers(const struct M3Tilegen* t, uint32_t* back, uint32_t* front);
// Those two with the Real3D's frame buffer between them, into out: model3VideoDraw's picture.
void model3VideoMix(const uint32_t* restrict fb3d, const uint32_t* restrict back, const uint32_t* restrict front,
	uint32_t* restrict out);

#endif
