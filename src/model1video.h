/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Model 1's picture: the System 24 tile layers (Sega's 315-5292 and its RAM) and the polygons the
// display lists describe, drawn as MAME 0.289's segaic24.cpp and model1_v.cpp draw them (BSD-3-Clause,
// Olivier Galibert); see LICENSES/BSD-3-Clause-MAME.txt.

#ifndef ARQ_MDL_MODEL1VIDEO_H
#define ARQ_MDL_MODEL1VIDEO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// What the video reads of the board's memory, each as the V60 sees it (little-endian words).
struct Model1VideoRam {
	const uint8_t* tile;       // 0x700000, 0x10000 bytes: the layers' maps, scroll and windows
	const uint8_t* chars;      // 0x780000, 0x80000 bytes: their characters
	const uint8_t* palette;    // 0x900000, 0x4000 bytes
	const uint8_t* colorXlat;  // 0x910000, 0xc000 bytes: the polygons' shading tables
	const uint8_t* list[2];    // 0x600000 and 0x610000, 0x10000 bytes each: the display lists
	uint16_t* listctl;         // 0x680000: which list is drawn (the drawing sets a bit of it)
	const uint8_t* polyRom;    // the set's polygon ROM, as little-endian floats
	uint32_t polyRomSize;
	uint64_t frame;            // the field's number (MAME's frame_number), for blinking colors
};

// The video's own state, for save states: the color and polygon RAMs the display lists fill, the light
// parameters and the view. No pointers, so that a state is a copy of it.
size_t model1VideoStateSize(void);
void model1VideoStateSave(void* data);
void model1VideoStateLoad(const void* data);

void model1VideoPower(void);

// Draws the field into out (496x384, XRGB8888), as MAME does when the vertical blank ends.
void model1VideoRender(const struct Model1VideoRam* ram, uint32_t* out);

// The tile layers alone, for the original Model 2 board (the same tile chip): Begin once a field, with
// the board's tile and character RAM in ram (the rest unused) and its 0x1000 pens (XRGB8888); then each
// drawing, as MAME's segas24_tile draw (layer: the map times 2, plus 1 for its second drawing), on the
// rows from first, every step-th. Rows can be drawn by several threads at once once TilesAll has worked
// out what the field's rows share.
void model1VideoTilesBegin(const struct Model1VideoRam* ram, const uint32_t* tilePens);
void model1VideoTilesAll(void);
void model1VideoDrawLayer(uint32_t* out, int layer, bool opaque, int first, int step);
// The one change the drawing makes to the board, to the list control register (which list it draws: MAME's
// set_current_render_list), made as the field is drawn. With it made first, the drawing changes the
// register no further, so it can be done from a copy of the board's memory, elsewhere.
void model1VideoSelectList(uint16_t* listctl);

// What the drawing met that it set aside, for the runner to report.
struct Model1VideoCounts {
	uint32_t quadsMost, pointsMost;  // the most a field held at once
	uint64_t dropped;                // polygons past the room for them
	uint64_t badAddresses;           // reads and writes outside the color or polygon RAM or ROM
	uint64_t listsCut;               // display lists walked too far without an end
	uint32_t polyRamMost;            // the highest word of the polygon RAM written, plus one
};
extern struct Model1VideoCounts model1VideoCounts;

#endif
