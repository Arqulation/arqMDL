/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "m3gpu.h"
#include "../model3real3d.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "m2layer.frag.h"
#include "m2layer.vert.h"
#include "m3poly.frag.h"
#include "m3poly.vert.h"

enum {
	WIDTH = 496,
	HEIGHT = 384,
};

struct M3Gpu {
	GfxDevice* device;
	int scale;
	GfxProgram* poly;
	GfxProgram* layer;
	GfxTexture* sheets;  // the texture RAM, 16-bit texels, sheet 1 below sheet 0
	GfxTexture* back;
	GfxTexture* front;
	// The 3D's picture (kept for a field that shows the last display list's again) and its depth:
	// premultiplied, its alpha what it leaves of the layers behind (1 where nothing is drawn), as
	// model3real3d.c keeps its frame buffer's cover.
	GfxTexture* polys;
	GfxTexture* depth;
};

void m3gpuDestroy(struct M3Gpu* G) {
	if (!G) {
		return;
	}
	GfxDevice* const D = G->device;
	GfxTexture* textures[] = { G->sheets, G->back, G->front, G->polys, G->depth };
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

static GfxTexture* makeTexture(struct M3Gpu* G, int width, int height, enum GfxFormat format, unsigned usage) {
	return gfxCreateTexture(G->device, &(struct GfxTextureInfo) { width, height, format, usage, 1 });
}

struct M3Gpu* m3gpuCreate(GfxDevice* device, int scale, char* error, size_t errorSize) {
	struct M3Gpu* G = calloc(1, sizeof(*G));
	if (!G || !device) {
		snprintf(error, errorSize, "%s", G ? "no device" : "out of memory");
		free(G);
		return NULL;
	}
	G->device = device;
	G->scale = scale < 1 ? 1 : scale > 8 ? 8 : scale;
	G->poly = gfxCreateProgram(device, &(struct GfxProgramInfo) { .vertex = GFX_CODE(m3poly_vert), .fragment = GFX_CODE(m3poly_frag),
		.bindings = { GFX_BIND_TEXTURE }, .constantBytes = 4 * sizeof(float), .name = "arqMDL Real3D" });
	G->layer = gfxCreateProgram(device, &(struct GfxProgramInfo) { .vertex = GFX_CODE(m2layer_vert), .fragment = GFX_CODE(m2layer_frag),
		.bindings = { GFX_BIND_TEXTURE }, .constantBytes = sizeof(uint32_t), .name = "arqMDL Model 3 layers" });
	int const w = WIDTH * G->scale, h = HEIGHT * G->scale;
	G->sheets = makeTexture(G, 2048, 2048, GFX_FORMAT_R16UI, GFX_TEXTURE_SAMPLED);
	G->back = makeTexture(G, WIDTH, HEIGHT, GFX_FORMAT_BGRA8, GFX_TEXTURE_SAMPLED);
	G->front = makeTexture(G, WIDTH, HEIGHT, GFX_FORMAT_BGRA8, GFX_TEXTURE_SAMPLED);
	G->polys = makeTexture(G, w, h, GFX_FORMAT_RGBA8, GFX_TEXTURE_TARGET | GFX_TEXTURE_SAMPLED);
	G->depth = makeTexture(G, w, h, GFX_FORMAT_DEPTH, GFX_TEXTURE_TARGET);
	if (!G->poly || !G->layer || !G->sheets || !G->back || !G->front || !G->polys || !G->depth) {
		snprintf(error, errorSize, "%s", gfxError(device));
		m3gpuDestroy(G);
		return NULL;
	}
	return G;
}

// The texture RAM's bands written since they were last sent
static void sendTextures(struct M3Gpu* G, struct Model3Scene* S) {
	for (uint64_t dirty = S->textureDirty; dirty; dirty &= dirty - 1) {
		int const i = __builtin_ctzll(dirty), page = i >> 5, band = i & 31;
		gfxUploadTexture(G->device, G->sheets, 0, page * 1024 + band * 32, 2048, 32, S->texture[page] + (size_t) band * 32 * 2048, 0);
	}
	S->textureDirty = 0;
}

// The triangles into the 3D's picture, a priority at a time, each with its depth cleared: those that
// write depth in order, then the translucent ones (already back to front)
static bool drawTriangles(struct M3Gpu* G, struct Model3Scene* S) {
	GfxDevice* const D = G->device;
	GfxRef corners = { 0 };
	if (S->cornerCount) {
		void* to = gfxStream(D, S->cornerCount * sizeof(struct Model3Corner), 16, &corners);
		if (!to) {
			return false;
		}
		memcpy(to, S->corners, S->cornerCount * sizeof(struct Model3Corner));
	}
	int const w = WIDTH * G->scale, h = HEIGHT * G->scale;
	gfxBeginPass(D, &(struct GfxPass) {
		.colors = { { G->polys, GFX_CLEAR, false, { 0, 0, 0, 1 } } },
		.depth = { G->depth, GFX_CLEAR, true, { 1, 0, 0, 0 } },
		.area = { 0, 0, w, h },
	});
	if (S->fill) {
		// the fog layer under the triangles (model3real3d.c's fillFor), the rectangle held to the picture
		int const s = G->scale;
		int const x0 = S->fillX > 0 ? S->fillX : 0, y0 = S->fillY > 0 ? S->fillY : 0;
		int const x1 = S->fillX + S->fillW < WIDTH ? S->fillX + S->fillW : WIDTH;
		int const y1 = S->fillY + S->fillH < HEIGHT ? S->fillY + S->fillH : HEIGHT;
		if (x1 > x0 && y1 > y0) {
			uint32_t const c = S->fill;
			gfxClearRect(D, 0, x0 * s, y0 * s, (x1 - x0) * s, (y1 - y0) * s, (float[4]) { (float) ((c >> 16) & 255) / 255.0f,
				(float) ((c >> 8) & 255) / 255.0f, (float) (c & 255) / 255.0f, (float) (255 - (c >> 24)) / 255.0f });
		}
	}
	if (S->cornerCount) {
		gfxViewport(D, 0, 0, (float) w, (float) h);
		struct GfxState state = {
			.topology = GFX_TRIANGLES,
			.depthTest = true,
			.depthWrite = true,
			.depthCompare = GFX_LESS_EQUAL,
			// the color blended by the pixel's own factor, and what it leaves of the layers behind by 1 less it
			.blend = true,
			.colorSrc = GFX_SRC_ALPHA, .colorDst = GFX_ONE_MINUS_SRC_ALPHA, .colorOp = GFX_ADD,
			.alphaSrc = GFX_ZERO, .alphaDst = GFX_ONE_MINUS_SRC_ALPHA, .alphaOp = GFX_ADD,
			.stride = sizeof(struct Model3Corner),
			.attributes = {
				{ GFX_FLOAT2, 0, offsetof(struct Model3Corner, x) },
				{ GFX_FLOAT4, 1, offsetof(struct Model3Corner, w) },
				{ GFX_FLOAT3, 2, offsetof(struct Model3Corner, in) },  // (and the highlight's cosine and brightness)
				{ GFX_UINT4, 3, offsetof(struct Model3Corner, a) },
				{ GFX_FLOAT3, 4, offsetof(struct Model3Corner, fogStart) },
				{ GFX_UINT4, 5, offsetof(struct Model3Corner, fogColor) },  // (and the spotlight's bits and fog color)
				{ GFX_FLOAT4, 6, offsetof(struct Model3Corner, spotX) },
				{ GFX_FLOAT4, 7, offsetof(struct Model3Corner, spotStart) },  // (and the levels of detail)
			},
		};
		struct GfxState translucent = state;
		translucent.depthWrite = false;
		float const k[4] = { 2.0f / WIDTH, 2.0f / HEIGHT, 0, 0 };
		for (int pri = 0; pri < MODEL3_PASSES; pri++) {
			uint32_t const first = S->start[pri], alpha = S->alpha[pri], end = S->start[pri + 1];
			if (first == end) {
				continue;
			}
			gfxClearRect(D, -1, 0, 0, w, h, (float[4]) { 1, 0, 0, 0 });
			for (int pass = 0; pass < 2; pass++) {
				uint32_t const from = pass ? alpha : first, to = pass ? end : alpha;
				if (from == to) {
					continue;
				}
				gfxUse(D, G->poly, pass ? &translucent : &state);
				gfxConstants(D, k, sizeof(k));
				gfxBindTexture(D, 0, G->sheets, (struct GfxSampler) { 0 });
				gfxBindVertices(D, corners);
				gfxDraw(D, (int) (to - from), (int) from);
			}
		}
	}
	gfxEndPass(D);
	return true;
}

static void drawLayer(struct M3Gpu* G, GfxTexture* picture, uint32_t mode) {
	// (3: premultiplied, over what is there by its alpha)
	gfxUse(G->device, G->layer, mode == 3 ? &(struct GfxState) { .topology = GFX_TRIANGLES, .blend = true,
		.colorSrc = GFX_ONE, .colorDst = GFX_SRC_ALPHA, .colorOp = GFX_ADD,
		.alphaSrc = GFX_ZERO, .alphaDst = GFX_ONE, .alphaOp = GFX_ADD } : &(struct GfxState) { .topology = GFX_TRIANGLES });
	gfxConstants(G->device, &mode, sizeof(mode));
	gfxBindTexture(G->device, 0, picture, (struct GfxSampler) { 0 });
	gfxDraw(G->device, 3, 0);
}

bool m3gpuDraw(struct M3Gpu* G, struct Model3Scene* S, GfxTexture* target) {
	GfxDevice* const D = G->device;
	sendTextures(G, S);
	if (S->polys == M3_POLYS_NEW && !drawTriangles(G, S)) {
		return false;
	}
	gfxUploadTexture(D, G->back, 0, 0, WIDTH, HEIGHT, S->back, 0);
	gfxUploadTexture(D, G->front, 0, 0, WIDTH, HEIGHT, S->front, 0);
	int const w = WIDTH * G->scale, h = HEIGHT * G->scale;
	gfxBeginPass(D, &(struct GfxPass) {
		.colors = { { target, GFX_DISCARD, false, { 0, 0, 0, 0 } } },
		.area = { 0, 0, w, h },
	});
	gfxViewport(D, 0, 0, (float) w, (float) h);
	drawLayer(G, G->back, 0);
	if (S->polys != M3_POLYS_NONE) {
		drawLayer(G, G->polys, 3);
	}
	drawLayer(G, G->front, 2);
	gfxEndPass(D);
	return true;
}
