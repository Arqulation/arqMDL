/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Model 2's fields drawn on the GPU, with Arqulators' gfx (Vulkan, or GL and GLES 3.0), at a whole number
// of times the board's resolution. The board gives each field as a scene (model2video.h's struct
// Model2Scene): its tile layers drawn by the CPU, behind and in front of the polygons, and the polygons
// as triangles in the order MAME's renderer draws them. The GPU draws the polygons as model2video.c
// does, a pixel at a time (the texture's level, its bilinear texels, the luma table and the color's
// shades), with the stencil keeping the first polygon drawn on each pixel, then puts the three pictures
// together. Only the GPU's own rasterization and floating point differ from the CPU's.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gfx.h"

struct Model2Scene;
struct M2Gpu;

// The renderer on a device, at scale times the board's resolution (1 to 8), or NULL with the reason in
// error.
struct M2Gpu* m2gpuCreate(GfxDevice* device, int scale, char* error, size_t errorSize);
void m2gpuDestroy(struct M2Gpu* gpu);
// The scene's field drawn into target (scale times 496x384). Clears the scene's textureDirty.
bool m2gpuDraw(struct M2Gpu* gpu, struct Model2Scene* scene, GfxTexture* target);
// A picture of the CPU's (XRGB8888, 496x384) drawn into target, each pixel as a block: Model 1's fields.
bool m2gpuPixels(struct M2Gpu* gpu, const uint32_t* pixels, GfxTexture* target);
