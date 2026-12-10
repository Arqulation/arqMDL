/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// The original Model 2 board's picture: its geometrizer, its z-sort and rasterizer, and the System 24
// tile layers over and under the polygons, as MAME 0.289's model2_v.cpp and model2rd.ipp draw them
// (BSD-3-Clause, R. Belmont, Olivier Galibert, ElSemi, Angelo Salese, Matthew Daniels); see
// LICENSES/BSD-3-Clause-MAME.txt.
#ifndef ARQ_MDL_MODEL2VIDEO_H
#define ARQ_MDL_MODEL2VIDEO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// What the video reads of the board's memory, each as the i960 sees it (little-endian words).
struct Model2VideoRam {
	const uint8_t* bufferRam;       // 0x900000, 0x20000 bytes: the geometrizer's command lists
	const uint8_t* tile;            // 0x1000000, 0x10000 bytes
	const uint8_t* chars;           // 0x1080000, 0x80000 bytes
	const uint8_t* palette;         // 0x1800000, 0x4000 bytes
	const uint8_t* colorXlat;       // 0x1810000, 0xc000 bytes
	const uint8_t* luma;            // 0x12800000's bytes, 0x8000
	const uint8_t* texture[2];      // 0x12000000 and 0x12400000, 0x200000 bytes each (MAME's u32 sheets)
	const uint8_t* frameBuffer[2];  // 0x11600000 and 0x11680000, 0x80000 bytes each
	const uint8_t* polyRom;         // the set's polygon ROM, as little-endian words
	uint32_t polyRomSize;
	const uint8_t* texRom;          // its texture ROM (texture points and headers), little-endian halves
	uint32_t texRomSize;
};

void model2VideoPower(void);
size_t model2VideoStateSize(void);
void model2VideoStateSave(void* data);
void model2VideoStateLoad(const void* data);

// The geometrizer takes in a field's command list from the buffer (MAME's geo_parse, at the vertical
// blank's start), from readStart (the i960's geo_read_start_address).
void model2VideoGeoParse(const struct Model2VideoRam* ram, uint32_t readStart);
// The field drawn into out (496x384, XRGB8888), as MAME does when the vertical blank ends, in two parts.
// model2VideoDrawBegin takes what the drawing needs of the video's state then (the tile layers' pens,
// brought up to date, and the screen's offsets). model2VideoDraw then draws from ram, the board's memory
// or a copy of it, on any thread, while the board runs on: the board's writes go to its own state, not
// the drawing's, but the next list (model2VideoGeoParse) and a save state must wait for it. frame is
// MAME's frame_number then, renderTest the render mode register's test bit.
void model2VideoDrawBegin(const struct Model2VideoRam* ram);
void model2VideoDraw(const struct Model2VideoRam* ram, bool renderTest, uint64_t frame, uint32_t* out);
// The polygons drawn in two bands, the even rows on a thread of their own (MDL_THREAD_DRAW2) and the odd
// ones by the caller, where a thread can be had; the same picture either way. Set between fields.
void model2VideoBands(bool on);

// The board's writes the video follows: a palette word (its index, 0-0x1fff), a word of the color
// table (its index), the z clip register, the tile chip's sync registers.
void model2VideoPaletteWrite(const struct Model2VideoRam* ram, uint32_t index);
void model2VideoColorXlatWrite(uint32_t index);
void model2VideoZclip(uint32_t data);
void model2VideoHsync(uint16_t data);
void model2VideoVsync(uint16_t data);
// The polygons the last field's list made (MAME's polygon_count_r).
uint32_t model2VideoPolygonCount(void);

struct Model2VideoCounts {
	uint64_t dropped;          // polygons past the room for them (MAME stops there)
	uint64_t badCommands;      // rasterizer commands MAME doesn't know (it stops there)
	uint32_t polygonsMost;     // the most a field held
};
extern struct Model2VideoCounts model2VideoCounts;

#endif
