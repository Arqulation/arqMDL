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

#include <stdint.h>

// At power-on: the set's video ROMs (MAME's interleave_vroms) and the board's Step (0x10 to 0x21).
void model3Real3dPower(int step);
// The display list's end: the textures in the FIFO uploaded, then the scene drawn into r->fb.
void model3Real3dRender(struct M3Real3D* r);
// A texture from the video ROMs: its header, and the address of its data there (in 32-bit words).
void model3Real3dVromTexture(struct M3Real3D* r, uint32_t address, uint32_t header);
// After a state is loaded: the textures decoded from texture RAM are dropped.
void model3Real3dLoaded(void);

// Triangles drawn since power-on.
extern uint64_t model3Real3dTriangles;

#endif
