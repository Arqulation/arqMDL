/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The Real3D Pro-1000's drawing: its texture uploads (from the FIFO and from the video ROMs), the walk of
// its display list (viewports, culling nodes, matrices, models), lighting, clipping and the drawing of
// its triangles into a 496x384 frame buffer, as MAME 0.289's model3_v.cpp does them, with poly.h's
// clipping and triangle setup and rgbutil's colour arithmetic (all BSD-3-Clause; see
// LICENSES/BSD-3-Clause-MAME.txt). The tile generator's layers go over and under the frame buffer
// (model3video.c).

#ifndef ARQ_MDL_MODEL3REAL3D_H
#define ARQ_MDL_MODEL3REAL3D_H

#include "model3video.h"

#include <stdbool.h>
#include <stdint.h>

// At power-on: the set's video ROMs (MAME's interleave_vroms) and the board's Step (0x10 to 0x21).
void model3Real3dPower(int step);
// The display list's end: the textures in the FIFO uploaded, then the scene drawn into r->fb (on the
// drawing thread, with model3Real3dThread: done once model3Real3dWait returns).
// below: a side facing away from the sun is darkened below the ambient light (Mars's mode word, bit 18).
void model3Real3dRender(struct M3Real3D* r, bool below);
// The scene drawn on a thread of its own, where the machine has a second core, while the board runs
// on: with the same pictures. Off until asked for.
bool model3Real3dThread(bool on);
// Returns once the scene handed to the thread is drawn (at once if none is), with the textures from the
// video ROMs that waited for it uploaded: before r->fb, the texture sheets or the triangle count are
// read or written.
void model3Real3dWait(void);
// A word of the display list's (ram 0), culling (1) or polygon RAM (2) written, at word (its index).
void model3Real3dWritten(int ram, uint32_t word);
// A texture from the video ROMs: its header, and the address of its data there (in 32-bit words).
void model3Real3dVromTexture(struct M3Real3D* r, uint32_t address, uint32_t header);
// After a state is loaded: the textures decoded from texture RAM are dropped.
void model3Real3dLoaded(void);
// After a state is loaded, with a scene (model3Real3dScene): the display list in the Real3D's memory made
// into the scene again, as the GPU has no picture of the state's last list. (The CPU's is in the state.)
void model3Real3dRedraw(struct M3Real3D* r, bool below);

// Polygons' edges smoothed, as the Real3D does, from the next display list on: off until asked for, as it takes
// a little time.
void model3Real3dSmooth(bool on);
// Exact (mdlMode): a scene for the GPU asks for each pixel's own depth.
void model3Real3dExact(bool on);

// Triangles drawn since power-on.
extern uint64_t model3Real3dTriangles;

// ---- For a GPU renderer (src/gpu/m3gpu.c)
//
// A triangle's corner: its place in the field's pixels; w, the depth MAME's z buffer compares (nearer is
// smaller, "less or equal" passes); 1/w, u/w and v/w (in 256ths of a texel), which MAME carries across
// the triangle in straight lines in screen space, and the lighting's intensity (0-255). The triangle's
// words, the same at each corner: a[0] its texture (M3_TEX_ bits), a[1] its kind (M3_KIND_), a[2] its
// color (0xRRGGBB), a[3] its transparency (0-32).
struct Model3Corner {
	float x, y;
	float side0, side1;  // how far the corner is from each of the triangle's sides (side2 the third), along M3_KIND_STEEP's axis
	float w, ooz, uoz, voz, in;
	float cosine, shineK;  // its highlight: how squarely the corner faces the sun, and its brightness (0 to 255)
	float side2;
	uint32_t a[4];
	float fogStart, fogDensity, fogI;  // the triangle's fog, as model3real3d.c's spans take it
	uint32_t fogColor;
	// its viewport's spotlight, as the spans take it: spot's bits 0-2 its color on the light (bit 3 set
	// when it lights the triangle, bit 4 when its fog color, spotFog, adds to the fog's); the ellipse's
	// centre and size, the start and extent
	uint32_t spot, spotFog, zPerW;  // (zPerW: a w to its distance, a float's bits)
	float spotX, spotY, spotW, spotH, spotStart, spotExtent;
	float lodK;  // the triangle's texture's level of detail, as model3real3d.c's spans take it
	float microK;  // and its detail texture's
};
enum {
	M3_TEX_X = 0,        // 6 bits: the texture's x in the sheet, in 32 texels
	M3_TEX_Y = 6,        // 5 bits: its y, in 32 texels
	M3_TEX_WIDTH = 11,   // 3 bits: log2 of its width over 32
	M3_TEX_HEIGHT = 14,  // 3 bits: log2 of its height over 32
	M3_TEX_FORMAT = 17,  // 3 bits
	M3_TEX_PAGE = 20,
	M3_TEX_MIRROR_U = 21, M3_TEX_MIRROR_V = 22,
	M3_TEX_CONTOUR = 24,  // cut out (contour): a grey format has no alpha then, its white is clear
	M3_TEX_INVERT = 25,   // its colors turned over
	M3_TEX_ALPHA = 23,   // its texture's own alpha used (a translucency mode bit, or contour)
};
// MAME's spans: solid, solid_trans, tex, tex_colormod, tex_contour, tex_alpha
enum { M3_KIND_SOLID, M3_KIND_SOLID_TRANS, M3_KIND_TEX, M3_KIND_COLORMOD, M3_KIND_CONTOUR, M3_KIND_TEX_ALPHA,
	// and from these bits: its highlight's shape (3 bits), its detail texture (6 bits; both struct Tri's in
	// model3real3d.c) and a texture that doesn't blend across its edges
	M3_KIND_SHINE = 8, M3_KIND_MICRO = 11, M3_KIND_CLAMP_U = 17, M3_KIND_CLAMP_V = 18,
	M3_KIND_CUT = 19,  // (cut out: a clear texel takes a neighbour's colour before the filter)
	M3_KIND_STEEP = 21,  // (3 bits: whether the distance to each side is along x; else y)
	M3_KIND_HALF = 20 };  // (which half of the checkerboard a translucent one is drawn on)
// A field as the GPU draws it: the tile layers under the 3D (back) and over it (front, 0xff000000 where
// none is drawn), both XRGB8888; the 3D's triangles (corners, three a triangle), by priority: priority
// p's from start[p] to start[p + 1], in order, with a cleared depth buffer; and the texture RAM as it was when they were made, with
// the 32-row bands of it changed since the GPU last read it (bit page * 32 + band). polys is what to
// draw: none, the last display list's again, or these.
enum { MODEL3_PASSES = 8 };  // each priority twice: its polygons, then those over all of them
enum { M3_POLYS_NONE, M3_POLYS_AGAIN, M3_POLYS_NEW };
struct Model3Scene {
	uint32_t back[496 * 384], front[496 * 384];
	int polys;
	struct Model3Corner* corners;
	uint32_t cornerCount, cornerSpace;
	uint32_t start[MODEL3_PASSES + 1];
	// The fog layer under the triangles (model3Real3dFill): its rectangle and premultiplied color, with
	// its cover in the top byte (0: none)
	int fillX, fillY, fillW, fillH;
	uint32_t fill;
	bool smoothing;  // the polygons' edges are to be smoothed (model3Real3dSmooth)
	bool exact;  // (model3Real3dExact)
	uint16_t texture[2][2048 * 1024];
	uint64_t textureDirty;
};
// Display lists made into scene's triangles instead of drawn (NULL: drawn again). Set between frames.
void model3Real3dScene(struct Model3Scene* scene);
// At the field's end: whether scene's triangles are new since the last field (model3.c fills its layers).
void model3Real3dField(struct Model3Scene* scene);

#endif
