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

// ---- For a GPU renderer (src/gpu/m2gpu.c)

// One corner of a polygon to draw, in the field's pixels (x right, y down), with its 1/z, u/z and v/z
// (for the GPU's interpolation to be MAME's: across the screen in a straight line), and the polygon's
// words, the same at each corner: a[0] the texture's layout (M2_TEX_ bits, below), a[1] its x and y in
// the sheet, a[2] the micro texture's, a[3] its level of detail; b[0] and b[1] the viewport's x and y
// range (low and high halves), b[2] the color (an index into colors) and the luma table's base (high
// half), b[3] the polygon's luma.
struct Model2Corner {
	float x, y, z, u, v;
	uint32_t a[4], b[4];
};
enum {
	M2_TEX_WIDTH = 0,      // 3 bits: log2 of the width over 32
	M2_TEX_HEIGHT = 3,     // 3 bits: log2 of the height over 32
	M2_TEX_WRAP_X = 6, M2_TEX_WRAP_Y = 7, M2_TEX_MIRROR_X = 8, M2_TEX_MIRROR_Y = 9,
	M2_TEX_MICRO = 10,     // a micro texture: 1 bit, then its smallest level in 2 bits
	M2_TEX_MICRO_LOD = 11,
	M2_TEX_SHEET = 13,     // which of the two sheets is the first level's
	M2_TEX_CHECKER = 14,
	M2_TEX_RENDERER = 15,  // 2 bits: textured (2), translucent (1)
};
// A field as the GPU draws it: the tile layers behind the polygons (back) and in front of them (front,
// 0xff000000 where none is drawn), both XRGB8888; the polygons, as triangles (corners, three a
// triangle, in the order they are drawn: a pixel keeps the first drawn on it); each color's 64 shades
// (a color's luma 0 to 63, XRGB8888) for the colors the polygons use; and the memory the GPU reads:
// the luma table and the two texture sheets, with the 64 KB pages of them written since the GPU last
// read them (bits 0-31 sheet 0's, 32-63 sheet 1's). polys is what to draw: none, the last field's again,
// or these.
enum { M2_POLYS_NONE, M2_POLYS_AGAIN, M2_POLYS_NEW };
struct Model2Scene {
	uint32_t back[496 * 384], front[496 * 384];
	int polys;
	struct Model2Corner* corners;
	uint32_t cornerCount, cornerSpace;
	uint32_t colors[1024 * 64];
	uint32_t colorFirst, colorEnd;  // the colors the polygons use are among colorFirst to colorEnd - 1
	const uint8_t* luma;
	const uint8_t* texture[2];
	uint64_t textureDirty;
};
// Fields drawn into scene, for the GPU, instead of pictures (NULL: pictures again). Set between fields.
// textureDirty is added to by the board (model2.c), and cleared by the renderer.
void model2VideoScene(struct Model2Scene* scene);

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
