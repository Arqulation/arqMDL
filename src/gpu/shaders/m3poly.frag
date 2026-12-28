#version 450
// A Real3D pixel, as model3real3d.c's spans make it (MAME's model3_renderer): the depth MAME's z buffer
// holds, the texel from 1/w, u/w and v/w, bilinear from the decoded texture with its mirrored halves, and
// the color's integer arithmetic. A translucent pixel is drawn on half of a checkerboard with its alpha, and
// m3mix.frag blends it with its neighbours.
layout(location = 0) in vec4 vP;
layout(location = 1) in float vIn;
layout(location = 2) flat in uvec4 vA;
layout(location = 3) flat in vec3 vFog;
layout(location = 4) flat in uint vFogColor;
layout(location = 5) in vec2 vAt;  // the pixel's place in the field
layout(location = 6) flat in vec4 vSpot;
layout(location = 7) flat in vec2 vSpotRange;
layout(location = 8) flat in uvec3 vSpotBits;  // (z: a w to its distance, a float's bits)
layout(location = 9) flat in float vLodK;  // the texture's level of detail, as model3real3d.c's lodFor
layout(location = 10) in float vCosine;  // the highlight's: the sun's cosine, and its brightness
layout(location = 11) flat in float vShineK;
layout(location = 12) flat in float vMicroK;  // the detail texture's level, likewise
layout(location = 13) in vec3 vSide;  // the triangle's sides from here, in the picture's pixels
layout(location = 0) out vec4 o;
layout(location = 1) out vec4 edge;  // (r: the nearest side's code, as model3real3d.c's edgeOf)

// The texture RAM: two sheets of 2048 by 1024 16-bit texels, sheet 1 below sheet 0.
layout(set = 0, binding = 0) uniform usampler2D sheets;

// model3real3d.h's M3_TEX_ bits and M3_KIND_ kinds
const uint TEX_X = 0u, TEX_Y = 6u, TEX_WIDTH = 11u, TEX_HEIGHT = 14u, TEX_FORMAT = 17u, TEX_PAGE = 20u, MIRROR_U = 21u,
	MIRROR_V = 22u, OWN_ALPHA = 23u;
const uint SOLID = 0u, SOLID_TRANS = 1u, TEX = 2u, COLORMOD = 3u, CONTOUR = 4u, TEX_ALPHA = 5u;

// A float to an int as x86-64 converts it: out of range, or NaN, gives the lowest int.
int toInt(float f) {
	return f >= -2147483648.0 && f < 2147483648.0 ? int(f) : int(0x80000000u);
}

// A float to a uint as gcc converts it on x86-64: through a 64-bit integer, its low half.
uint toU32(float f) {
	if (f >= 0.0 && f < 4294967296.0) {
		return uint(f);
	}
	if (f < 0.0 && f > -2147483648.0) {
		return uint(int(f));
	}
	if (!(f > -9.2233720e18 && f < 9.2233720e18)) {
		return 0u;
	}
	return uint(f - floor(f / 4294967296.0) * 4294967296.0);
}

uint pal4(uint v) {
	return (v & 15u) * 17u;
}

uint pal5(uint v) {
	v &= 31u;
	return (v << 3) | (v >> 2);
}

uvec4 plainTexel(uint t, uint format) {
	// as a, r, g, b
	if (format == 0u) return uvec4((t & 0x8000u) != 0u ? 0u : 255u, pal5(t >> 10), pal5(t >> 5), pal5(t));
	if (format == 1u) return uvec4(pal4(t >> 4), uvec3(pal4(t)));
	if (format == 2u) return uvec4(pal4(t), uvec3(pal4(t >> 4)));
	if (format == 3u) return uvec4(pal4(t >> 12), uvec3(pal4(t >> 8)));
	if (format == 4u) return uvec4(pal4(t >> 8), uvec3(pal4(t >> 12)));
	if (format == 5u) return uvec4((t & 255u) != 255u ? 255u : 0u, uvec3(t & 255u));
	if (format == 6u) return uvec4((t >> 8) != 255u ? 255u : 0u, uvec3(t >> 8));
	if (format >= 8u) {
		uint g = (t >> ((format - 8u) * 4u)) & 15u;  // (cut out: the grey nibble, white clear)
		return uvec4(g != 15u ? 255u : 0u, uvec3(pal4(g)));
	}
	return uvec4(pal4(t), pal4(t >> 12), pal4(t >> 8), pal4(t >> 4));
}

uint field(uint w, uint at, uint bits) {
	return (w >> at) & ((1u << bits) - 1u);
}

// (with its colors turned over if the polygon says so)
uvec4 texel(uint t, uint format) {
	uvec4 c = plainTexel(t, format);
	return field(vA.x, 25u, 1u) != 0u ? uvec4(c.x, uvec3(255u) - c.yzw) : c;
}

// A texel of the texture with its mirrored halves, as model3real3d.c's fetch: the sheet's texels in a
// line, wrapping as written.
uvec4 fetch(uint u, uint v) {
	uint pw = 32u << field(vA.x, TEX_WIDTH, 3u), ph = 32u << field(vA.x, TEX_HEIGHT, 3u);
	if (u >= pw) {
		u = 2u * pw - 1u - u;
	}
	if (v >= ph) {
		v = 2u * ph - 1u - v;
	}
	uint i = ((field(vA.x, TEX_Y, 5u) * 32u + v) * 2048u + field(vA.x, TEX_X, 6u) * 32u + u) & 0x1fffffu;
	uint t = texelFetch(sheets, ivec2(int(i & 2047u), int((i >> 11) + field(vA.x, TEX_PAGE, 1u) * 1024u)), 0).r;
	return texel(t, field(vA.x, TEX_FORMAT, 3u) + field(vA.x, 24u, 1u) * 7u);
}

// rgbaint_t::bilinear_filter as its SSE2 version rounds
uvec4 bilinear(uvec4 c00, uvec4 c01, uvec4 c10, uvec4 c11, uint u, uint v) {
	uvec4 top = (c00 * (256u - u) + c01 * u) >> 1;
	uvec4 bot = (c10 * (256u - u) + c11 * u) >> 1;
	return min((top * (256u - v) + bot * v) >> 15, uvec4(255u));
}

uvec4 spread(uvec4 from, uvec4 to) {
	return from.x > to.x ? uvec4(to.x, from.yzw) : to;
}

// The four blended, a cut out texture's clear ones in a neighbour's colour (model3real3d.c's bilinearCut)
uvec4 filtered(uvec4 c00, uvec4 c01, uvec4 c10, uvec4 c11, uint u, uint v) {
	if (field(vA.y, 19u, 1u) != 0u) {
		c01 = spread(c00, c01);
		c10 = spread(c00, c10);
		c00 = spread(c01, c00);
		c11 = spread(c01, c11);
		c00 = spread(c10, c00);
		c11 = spread(c10, c11);
		c10 = spread(c11, c10);
		c01 = spread(c11, c01);
	}
	return bilinear(c00, c01, c10, c11, u, v);
}

// A texel of level k (1 and past) of the texture, as model3real3d.c's fetchLevel: from its mipmap area,
// wrapping in it.
const uint MIP_X[9] = uint[](1024u, 1536u, 1792u, 1920u, 1984u, 2016u, 2032u, 2040u, 2044u);
const uint MIP_Y[9] = uint[](512u, 768u, 896u, 960u, 992u, 1008u, 1016u, 1020u, 1022u);
uvec4 fetchLevel(uint k, uint u, uint v) {
	uint pw = (32u << field(vA.x, TEX_WIDTH, 3u)) >> k, ph = (32u << field(vA.x, TEX_HEIGHT, 3u)) >> k;
	if (u >= pw) {
		u = 2u * pw - 1u - u;
	}
	if (v >= ph) {
		v = 2u * ph - 1u - v;
	}
	uint x = MIP_X[k - 1u] + ((((field(vA.x, TEX_X, 6u) * 32u) >> k) + u) & (2047u >> k));
	uint y = MIP_Y[k - 1u] + ((((field(vA.x, TEX_Y, 5u) * 32u) >> k) + v) & (1023u >> k));
	uint t = texelFetch(sheets, ivec2(int(x), int(y + field(vA.x, TEX_PAGE, 1u) * 1024u)), 0).r;
	return texel(t, field(vA.x, TEX_FORMAT, 3u) + field(vA.x, 24u, 1u) * 7u);
}

uvec4 texLevel(uint k, uint u, uint v) {
	u >>= k;
	v >>= k;
	uint umask = (((field(vA.x, MIRROR_U, 1u) != 0u ? 64u : 32u) << field(vA.x, TEX_WIDTH, 3u)) - 1u) >> k;
	uint vmask = (((field(vA.x, MIRROR_V, 1u) != 0u ? 64u : 32u) << field(vA.x, TEX_HEIGHT, 3u)) - 1u) >> k;
	uint u0 = (u >> 8) & umask, v0 = (v >> 8) & vmask;
	u -= 128u;  // (a texel's middle is half a texel in)
	v -= 128u;
	uint u1 = (u >> 8) & umask, v1 = (v >> 8) & vmask;
	uint u2 = (u1 + 1u) & umask, v2 = (v1 + 1u) & vmask;
	if (u2 == 0u && field(vA.y, 17u, 1u) != 0u) {
		u1 = u0 == 0u ? 0u : u1;  // (its last texel not blended with its first, at either end)
		u2 = u1;
	}
	if (v2 == 0u && field(vA.y, 18u, 1u) != 0u) {
		v1 = v0 == 0u ? 0u : v1;
		v2 = v1;
	}
	if (k == 0u) {
		return filtered(fetch(u1, v1), fetch(u2, v1), fetch(u1, v2), fetch(u2, v2), u & 255u, v & 255u);
	}
	return filtered(fetchLevel(k, u1, v1), fetchLevel(k, u2, v1), fetchLevel(k, u1, v2), fetchLevel(k, u2, v2),
		u & 255u, v & 255u);
}

// The texel with its detail texture, as model3real3d.c's texMicro
uvec4 microTexel(uint u, uint v) {
	uint id = field(vA.y, 11u, 3u);
	uint x = (id & 2u) * 64u + (u & 127u), y = (id & 1u) * 128u + (id & 4u) * 64u + (v & 127u);
	uint t = texelFetch(sheets, ivec2(int(x), int(y + (1u - field(vA.x, TEX_PAGE, 1u)) * 1024u)), 0).r;
	return texel(t, field(vA.x, TEX_FORMAT, 3u) + field(vA.x, 24u, 1u) * 7u);
}

uvec4 micro(uvec4 c, uint u, uint v) {
	uint least = field(vA.y, 15u, 2u);
	float f = (float(floatBitsToUint(vP.y)) * (1.0 / 4194304.0)) - vMicroK;
	if (field(vA.y, 14u, 1u) == 0u || !(f > 0.0)) {
		return c;
	}
	uint k = uint(min(f * 128.0 / float(1u << least), 128.0));
	uint s = 1u << least;  // (1, 2, 4 or 8 bits: 2, 4, 16 or 256 times)
	u = (u << s) - 128u;
	v = (v << s) - 128u;
	uint u1 = u >> 8, v1 = v >> 8;
	uvec4 b = filtered(microTexel(u1, v1), microTexel(u1 + 1u, v1), microTexel(u1, v1 + 1u), microTexel(u1 + 1u, v1 + 1u),
		u & 255u, v & 255u);
	return (c * (256u - k) + b * k) >> 8;
}

// The texel at the pixel, as model3real3d.c's texFetch: the texture itself up close, else from two levels
uvec4 texFetch() {
	float intz = 1.0 / vP.y;
	uint u = toU32(vP.z * intz), v = toU32(vP.w * intz);
	float lod = vLodK - (float(floatBitsToUint(vP.y)) * (1.0 / 4194304.0));
	uint levels = min(field(vA.x, TEX_WIDTH, 3u), field(vA.x, TEX_HEIGHT, 3u)) + 4u;
	if (!(lod > 0.0)) {
		return micro(texLevel(0u, u, v), u, v);
	}
	if (lod >= float(levels)) {
		return texLevel(levels, u, v);
	}
	uint k = uint(lod);
	int g = int((lod - float(k)) * 512.0) - 128;  // (only the fraction's middle half blends, as there)
	if (g <= 0) {
		return texLevel(k, u, v);
	}
	if (g >= 256) {
		return texLevel(k + 1u, u, v);
	}
	uint f = uint(g);
	return (texLevel(k, u, v) * (256u - f) + texLevel(k + 1u, u, v) * f) >> 8;
}

// rgbaint_t's scale_imm_and_clamp (each channel times scale, over 256)
uvec4 scaleImm(uvec4 c, int scale) {
	return uvec4(clamp((ivec4(c) * scale) >> 8, 0, 255));
}

// rgbaint_t's scale_and_clamp (each channel times the other's)
uvec4 scaleBy(uvec4 c, uvec4 by) {
	return min((c * by) >> 8, uvec4(255u));
}

// The triangle's fog at the pixel's w, as model3real3d.c's fogged: the start plus density times
// w (the pixel's own, 1 over its 1/w), held to 0 to 1, times the polygon's fog intensity, of the fog
// color in 256ths.
uvec4 fogged(uvec4 c) {
	if (!(vFog.z > 0.0 && (vFog.y != 0.0 || vFog.x > 0.0))) {
		return c;
	}
	float f = clamp(vFog.x + ((1.0 / vP.y) * vFog.y), 0.0, 1.0);
	uint k = min(uint((f * vFog.z * 256.0) + 0.5), 256u), j = 256u - k;
	uvec4 fc = uvec4(0u, (vFogColor >> 16) & 255u, (vFogColor >> 8) & 255u, vFogColor & 255u);
	return (c * j + fc * k) >> 8;
}

// The highlight at the pixel, 0 to 255 (its shape in the kind's word, from bit 8), as model3real3d.c's
uint shineAt() {
	uint shape = field(vA.y, 8u, 3u);
	if (shape == 0u) {
		return 0u;
	}
	float k = vShineK;
	if (shape < 5u) {
		float c = clamp(vCosine, 0.0, 1.0);
		c *= c;
		c *= c;
		c *= c;
		for (uint i = 1u; i < shape; i++) {
			c *= c;
		}
		k *= c;
	}
	return uint(clamp(k, 0.0, 255.0));
}

uvec4 addShine(uvec4 c) {
	return uvec4(c.x, min(c.yzw + shineAt(), uvec3(255u)));
}

vec4 out8(uvec4 argb, float alpha) {
	argb = fogged(argb);
	return vec4(vec3(argb.yzw) / 255.0, alpha);
}

// The pixel lit by in8 and fogged, with its viewport's spotlight as model3real3d.c's spotShaded
vec4 shade(uvec4 c, int in8, float alpha) {
	if (vSpotBits.x == 0u) {
		return out8(addShine(scaleImm(c, in8)), alpha);
	}
	float z = 1.0 / vP.y, d0 = z * uintBitsToFloat(vSpotBits.z);
	vec2 e2 = (vAt - vSpot.xy) / vSpot.zw;
	float e = max(1.0 - dot(e2, e2), 0.0);
	bool on = d0 >= vSpotRange.x;
	float lobe = 0.0;
	if (on && vSpotRange.y > 0.0 && e > 0.0) {
		float d = min(vSpotRange.x + vSpotRange.y - d0, 0.0);
		float q = (d / (1.0 + vSpotRange.y)) - 1.0;
		lobe = e / (q * q);
	}
	uvec4 o;
	uint bits = vSpotBits.x;
	if ((bits & 8u) != 0u && lobe > 0.0) {
		float fin = float(in8);
		// (as a, r, g, b: red is bit 2, green 1, blue 0)
		vec3 light = vec3(fin) + vec3((bits & 4u) != 0u ? lobe * 255.0 : 0.0, (bits & 2u) != 0u ? lobe * 255.0 : 0.0,
			(bits & 1u) != 0u ? lobe * 255.0 : 0.0);
		uvec3 l = uvec3(clamp(light, 0.0, 65535.0));
		o = uvec4(c.x, min((c.yzw * l) >> 8, uvec3(255u)));
	} else {
		o = scaleImm(c, in8);
	}
	o = addShine(o);
	if (!(vFog.z > 0.0 && (vFog.y != 0.0 || vFog.x > 0.0))) {
		return vec4(vec3(o.yzw) / 255.0, alpha);
	}
	float f = clamp(vFog.x + (z * vFog.y), 0.0, 1.0);
	uint k = min(uint((f * vFog.z * 256.0) + 0.5), 256u), j = 256u - k;
	vec3 sf = vec3(uvec3((vSpotBits.y >> 16) & 255u, (vSpotBits.y >> 8) & 255u, vSpotBits.y & 255u));
	vec3 fc = vec3(uvec3((vFogColor >> 16) & 255u, (vFogColor >> 8) & 255u, vFogColor & 255u));
	if ((bits & 16u) != 0u && on) {
		fc += e * sf;
	}
	uvec3 fch = uvec3(min(fc + 0.5, vec3(255.0)));
	return vec4(vec3((o.yzw * j + fch * k) >> 8) / 255.0, alpha);
}

// A translucent polygon's alpha, 0 to 255, as model3real3d.c's onHalf
float onHalf(uint fa) {
	if (fa >= 255u) {
		return 1.0;
	}
	if (fa < 8u || ((uint(gl_FragCoord.x) + uint(gl_FragCoord.y) + 1u) & 1u) != field(vA.y, 20u, 1u)) {
		discard;
	}
	return float(fa) / 255.0;
}

// The nearest of the polygon's sides, if under a pixel off: which neighbour is that way (left, right, above,
// below) in bits 6 and 7, and under them 1 plus how far, in 62nds
float edgeCode() {
	float best = 1.0;
	uint code = 0u;
	for (int i = 0; i < 3; i++) {
		float far = abs(vSide[i]);
		if (far < best) {
			best = far;
			code = (field(vA.y, 21u + uint(i), 1u) != 0u ? 0u : 128u) | (vSide[i] < 0.0 ? 0u : 64u) |
				(1u + uint(far * 62.0 + 0.5));
		}
	}
	return float(code) / 255.0;
}

void main() {
	edge = vec4(edgeCode(), 0.0, 0.0, 1.0);
#ifndef EARLY_DEPTH  // (m3poly.vert's)
	// w times 2^-34: exact, so every w keeps its order, and below the cleared 1.0 as MAME's are below its
	// cleared 1e10
	gl_FragDepth = vP.x * exp2(-34.0);
#endif
	uint kind = vA.y & 255u;
	int in8 = toInt(vIn);
	uvec4 color = uvec4(0u, (vA.z >> 16) & 255u, (vA.z >> 8) & 255u, vA.z & 255u);
	if (kind == SOLID) {
		o = shade(color, in8, 1.0);
		return;
	}
	if (kind == SOLID_TRANS) {
		uint t = vA.w;
		uint trans = ((t << 3) | (t >> 2)) & 255u;
		o = shade(color, in8, onHalf(trans == 255u ? 255u : max(trans, shineAt())));
		return;
	}
	uvec4 tx = texFetch();
	if (kind == TEX) {
		o = shade(tx, in8, 1.0);
	} else if (kind == COLORMOD) {
		o = shade(scaleBy(tx, color), in8, 1.0);
	} else if (kind == CONTOUR) {
		if (tx.x < 32u) {
			discard;
		}
		o = shade(scaleBy(tx, color), in8, 1.0);
	} else {
		// the texel's alpha times the polygon's transparency in 32nds, as model3real3d.c's
		uint fa = ((field(vA.x, OWN_ALPHA, 1u) != 0u ? tx.x : 255u) * vA.w) >> 5;
		if (fa < 8u) {
			discard;
		}
		if (fa < 255u) {
			fa = max(fa, shineAt());
		}
		o = shade((vA.z & 0xffffffu) != 0xffffffu ? scaleBy(tx, color) : tx, in8, onHalf(fa));
	}
}
