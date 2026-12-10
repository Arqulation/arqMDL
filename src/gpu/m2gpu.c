/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "m2gpu.h"
#include "../model2video.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "m2layer.frag.h"
#include "m2layer.vert.h"
#include "m2poly.frag.h"
#include "m2poly.vert.h"

enum {
	WIDTH = 496,
	HEIGHT = 384,
	LUMA_BYTES = 0x8000,
};

struct M2Gpu {
	GfxDevice* device;
	int scale;
	GfxProgram* poly;
	GfxProgram* layer;
	// The two sheets (words, sheet 1 below sheet 0), the luma table (a byte a word), the colors' shades
	GfxTexture* sheets;
	GfxTexture* luma;
	GfxTexture* colors;
	// The tile layers behind and in front of the polygons, and a picture of the CPU's
	GfxTexture* back;
	GfxTexture* front;
	GfxTexture* pixels;
	// The polygons' picture (kept for a field that shows the last list's again) and its stencil
	GfxTexture* polys;
	GfxTexture* stencil;
	uint8_t lumaSent[LUMA_BYTES];
	bool lumaKnown;
	uint32_t lumaWords[LUMA_BYTES];
};

struct PolyConstants {
	float screen[4];
	float scale;
};

void m2gpuDestroy(struct M2Gpu* G) {
	if (!G) {
		return;
	}
	GfxDevice* const D = G->device;
	GfxTexture* textures[] = { G->sheets, G->luma, G->colors, G->back, G->front, G->pixels, G->polys, G->stencil };
	for (size_t i = 0; i < sizeof(textures) / sizeof(textures[0]); i++) {
		if (textures[i]) {
			gfxDestroyTexture(D, textures[i]);
		}
	}
	if (G->poly) {
		gfxDestroyProgram(D, G->poly);
	}
	if (G->layer) {
		gfxDestroyProgram(D, G->layer);
	}
	free(G);
}

static GfxTexture* makeTexture(struct M2Gpu* G, int width, int height, enum GfxFormat format, unsigned usage) {
	return gfxCreateTexture(G->device, &(struct GfxTextureInfo) { width, height, format, usage, 1 });
}

struct M2Gpu* m2gpuCreate(GfxDevice* device, int scale, char* error, size_t errorSize) {
	struct M2Gpu* G = calloc(1, sizeof(*G));
	if (!G || !device) {
		snprintf(error, errorSize, "%s", G ? "no device" : "out of memory");
		free(G);
		return NULL;
	}
	G->device = device;
	G->scale = scale < 1 ? 1 : scale > 8 ? 8 : scale;
	G->poly = gfxCreateProgram(device, &(struct GfxProgramInfo) { .vertex = GFX_CODE(m2poly_vert), .fragment = GFX_CODE(m2poly_frag),
		.bindings = { GFX_BIND_TEXTURE, GFX_BIND_TEXTURE, GFX_BIND_TEXTURE }, .constantBytes = sizeof(struct PolyConstants),
		.name = "arqMDL polygons" });
	G->layer = gfxCreateProgram(device, &(struct GfxProgramInfo) { .vertex = GFX_CODE(m2layer_vert), .fragment = GFX_CODE(m2layer_frag),
		.bindings = { GFX_BIND_TEXTURE }, .constantBytes = sizeof(uint32_t), .name = "arqMDL layers" });
	int const w = WIDTH * G->scale, h = HEIGHT * G->scale;
	G->sheets = makeTexture(G, 1024, 1024, GFX_FORMAT_R32UI, GFX_TEXTURE_SAMPLED);
	G->luma = makeTexture(G, 256, LUMA_BYTES / 256, GFX_FORMAT_R32UI, GFX_TEXTURE_SAMPLED);
	G->colors = makeTexture(G, 64, 1024, GFX_FORMAT_BGRA8, GFX_TEXTURE_SAMPLED);
	G->back = makeTexture(G, WIDTH, HEIGHT, GFX_FORMAT_BGRA8, GFX_TEXTURE_SAMPLED);
	G->front = makeTexture(G, WIDTH, HEIGHT, GFX_FORMAT_BGRA8, GFX_TEXTURE_SAMPLED);
	G->pixels = makeTexture(G, WIDTH, HEIGHT, GFX_FORMAT_BGRA8, GFX_TEXTURE_SAMPLED);
	G->polys = makeTexture(G, w, h, GFX_FORMAT_RGBA8, GFX_TEXTURE_TARGET | GFX_TEXTURE_SAMPLED);
	G->stencil = makeTexture(G, w, h, GFX_FORMAT_DEPTH_STENCIL, GFX_TEXTURE_TARGET);
	if (!G->poly || !G->layer || !G->sheets || !G->luma || !G->colors || !G->back || !G->front || !G->pixels || !G->polys || !G->stencil) {
		snprintf(error, errorSize, "%s", gfxError(device));
		m2gpuDestroy(G);
		return NULL;
	}
	return G;
}

// The sheets' pages written since they were last sent, and the luma table if it changed
static void sendMemory(struct M2Gpu* G, struct Model2Scene* S) {
	for (uint64_t dirty = S->textureDirty; dirty; dirty &= dirty - 1) {
		int const i = __builtin_ctzll(dirty), sheet = i >> 5, page = i & 31;
		// a 64 KB page is 16 rows of 1024 words
		gfxUploadTexture(G->device, G->sheets, 0, sheet * 512 + page * 16, 1024, 16, S->texture[sheet] + ((size_t) page << 16), 0);
	}
	S->textureDirty = 0;
	if (!G->lumaKnown || memcmp(G->lumaSent, S->luma, LUMA_BYTES)) {
		memcpy(G->lumaSent, S->luma, LUMA_BYTES);
		for (int i = 0; i < LUMA_BYTES; i++) {
			G->lumaWords[i] = S->luma[i];
		}
		gfxUploadTexture(G->device, G->luma, 0, 0, 256, LUMA_BYTES / 256, G->lumaWords, 0);
		G->lumaKnown = true;
	}
}

// The polygons into their picture, the first drawn on a pixel kept (the stencil)
static bool drawPolygons(struct M2Gpu* G, struct Model2Scene* S) {
	GfxDevice* const D = G->device;
	GfxRef corners = { 0 };
	if (S->cornerCount) {
		void* to = gfxStream(D, S->cornerCount * sizeof(struct Model2Corner), 16, &corners);
		if (!to) {
			return false;
		}
		memcpy(to, S->corners, S->cornerCount * sizeof(struct Model2Corner));
	}
	if (S->colorFirst < S->colorEnd) {
		gfxUploadTexture(D, G->colors, 0, (int) S->colorFirst, 64, (int) (S->colorEnd - S->colorFirst), S->colors + S->colorFirst * 64, 0);
	}
	int const w = WIDTH * G->scale, h = HEIGHT * G->scale;
	gfxBeginPass(D, &(struct GfxPass) {
		.colors = { { G->polys, GFX_CLEAR, false, { 0, 0, 0, 0 } } },
		.depth = { G->stencil, GFX_CLEAR, true, { 1, 0, 0, 0 } },
		.area = { 0, 0, w, h },
	});
	if (S->cornerCount) {
		gfxViewport(D, 0, 0, (float) w, (float) h);
		struct GfxState state = {
			.topology = GFX_TRIANGLES,
			.stencil = true,
			.stencilCompare = GFX_EQUAL,
			.stencilFail = GFX_KEEP,
			.stencilPass = GFX_INVERT,
			.stencilDepthFail = GFX_KEEP,
			.stencilRead = 0xff,
			.stencilWrite = 0xff,
			.stride = sizeof(struct Model2Corner),
			.attributes = {
				{ GFX_FLOAT2, 0, offsetof(struct Model2Corner, x) },
				{ GFX_FLOAT3, 1, offsetof(struct Model2Corner, z) },
				{ GFX_UINT4, 2, offsetof(struct Model2Corner, a) },
				{ GFX_UINT4, 3, offsetof(struct Model2Corner, b) },
			},
		};
		gfxUse(D, G->poly, &state);
		struct PolyConstants k = { { 2.0f / WIDTH, 2.0f / HEIGHT, 0, 0 }, (float) G->scale };
		gfxConstants(D, &k, sizeof(k));
		gfxStencilReference(D, 0);
		gfxBindTexture(D, 0, G->sheets, (struct GfxSampler) { 0 });
		gfxBindTexture(D, 1, G->luma, (struct GfxSampler) { 0 });
		gfxBindTexture(D, 2, G->colors, (struct GfxSampler) { 0 });
		gfxBindVertices(D, corners);
		gfxDraw(D, (int) S->cornerCount, 0);
	}
	gfxEndPass(D);
	return true;
}

static void drawLayer(struct M2Gpu* G, GfxTexture* picture, uint32_t mode) {
	gfxUse(G->device, G->layer, &(struct GfxState) { .topology = GFX_TRIANGLES });
	gfxConstants(G->device, &mode, sizeof(mode));
	gfxBindTexture(G->device, 0, picture, (struct GfxSampler) { 0 });
	gfxDraw(G->device, 3, 0);
}

static void beginTarget(struct M2Gpu* G, GfxTexture* target) {
	int const w = WIDTH * G->scale, h = HEIGHT * G->scale;
	gfxBeginPass(G->device, &(struct GfxPass) {
		.colors = { { target, GFX_DISCARD, false, { 0, 0, 0, 0 } } },
		.area = { 0, 0, w, h },
	});
	gfxViewport(G->device, 0, 0, (float) w, (float) h);
}

bool m2gpuDraw(struct M2Gpu* G, struct Model2Scene* S, GfxTexture* target) {
	GfxDevice* const D = G->device;
	sendMemory(G, S);
	if (S->polys == M2_POLYS_NEW && !drawPolygons(G, S)) {
		return false;
	}
	gfxUploadTexture(D, G->back, 0, 0, WIDTH, HEIGHT, S->back, 0);
	gfxUploadTexture(D, G->front, 0, 0, WIDTH, HEIGHT, S->front, 0);
	beginTarget(G, target);
	drawLayer(G, G->back, 0);
	if (S->polys != M2_POLYS_NONE) {
		drawLayer(G, G->polys, 1);
	}
	drawLayer(G, G->front, 2);
	gfxEndPass(D);
	return true;
}

bool m2gpuPixels(struct M2Gpu* G, const uint32_t* pixels, GfxTexture* target) {
	gfxUploadTexture(G->device, G->pixels, 0, 0, WIDTH, HEIGHT, pixels, 0);
	beginTarget(G, target);
	drawLayer(G, G->pixels, 0);
	gfxEndPass(G->device);
	return true;
}
