/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Model 3's fields drawn on the GPU, with Arqulators' gfx (Vulkan, or GL and GLES 3.0), at a whole number
// of times the board's resolution, as m2gpu.c draws Model 2's. The board gives each field as a scene
// (model3real3d.h's struct Model3Scene): its tile layers drawn by the CPU, under and over the 3D, and the
// Real3D's triangles in the order MAME's renderer draws them, by priority. The GPU draws each pixel as
// model3real3d.c does (the texel, the bilinear filter, the color's arithmetic) with a float depth buffer
// compared as MAME's z buffer is; its own rasterization, floating point and blending differ from the
// CPU's.

#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "gfx.h"

struct Model3Scene;
struct M3Gpu;

// The renderer on a device, at scale times the board's resolution (1 to 8), or NULL with the reason in
// error.
struct M3Gpu* m3gpuCreate(GfxDevice* device, int scale, char* error, size_t errorSize);
void m3gpuDestroy(struct M3Gpu* gpu);
// The scene's field drawn into target (scale times 496x384). Clears the scene's textureDirty.
bool m3gpuDraw(struct M3Gpu* gpu, struct Model3Scene* scene, GfxTexture* target);
