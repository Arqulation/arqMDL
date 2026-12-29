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

uint field(uint w, uint at, uint bits) {
	return (w >> at) & ((1u << bits) - 1u);
}

// Colors are a, r, g, b, whole numbers from 0 to 255 in floats: the CPU's integer arithmetic comes out the same
// in them, as nothing here needs over 24 bits, and a GPU multiplies them faster.

// How the texture's texels are read, from its format (readFormat): where each color is, how many bits, and what
// makes 255 of the most; the alpha's place, and the value that is clear if it is only on or off.
uvec3 colorAt;
uint colorBits, alphaAt, alphaBits, alphaClear;
float colorTimes, turned;
const uint GRADED = 0xffffffffu;

void readFormat() {
	uint format = field(vA.x, TEX_FORMAT, 3u) + field(vA.x, 24u, 1u) * 7u;
	turned = field(vA.x, 25u, 1u) != 0u ? 255.0 : 0.0;  // (its colors turned over if the polygon says so)
	colorBits = 15u;
	colorTimes = 17.0;
	alphaBits = 15u;
	alphaClear = GRADED;
	if (format == 0u) {
		colorAt = uvec3(10u, 5u, 0u);
		colorBits = 31u;
		colorTimes = 8.25;
		alphaAt = 15u;
		alphaBits = 1u;
		alphaClear = 1u;
	} else if (format == 7u) {
		colorAt = uvec3(12u, 8u, 4u);
		alphaAt = 0u;
	} else if (format >= 8u) {  // (cut out: the grey nibble, white clear)
		alphaAt = (format - 8u) * 4u;
		colorAt = uvec3(alphaAt);
		alphaClear = 15u;
	} else if (format >= 5u) {
		alphaAt = (format - 5u) * 8u;
		colorAt = uvec3(alphaAt);
		colorBits = 255u;
		colorTimes = 1.0;
		alphaBits = 255u;
		alphaClear = 255u;
	} else {  // (a grey nibble and an alpha nibble)
		colorAt = uvec3((format - 1u) * 4u);
		alphaAt = colorAt.x ^ 4u;
	}
}

vec4 texel(uint t) {
	uint a = (t >> alphaAt) & alphaBits;
	return vec4(alphaClear == GRADED ? float(a) * 17.0 : a == alphaClear ? 0.0 : 255.0,
		abs(turned - floor(vec3((uvec3(t) >> colorAt) & colorBits) * colorTimes)));
}

vec4 spread(vec4 from, vec4 to) {
	return from.x > to.x ? vec4(to.x, from.yzw) : to;
}

// Four texels (the upper two, then the lower two) blended as rgbaint_t::bilinear_filter's SSE2 version rounds,
// a cut out texture's clear ones in a neighbour's colour (model3real3d.c's bilinearCut)
vec4 filtered(uvec4 t, uint u, uint v) {
	vec4 c00 = texel(t.x), c01 = texel(t.y), c10 = texel(t.z), c11 = texel(t.w);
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
	float x = float(u & 255u), y = float(v & 255u);
	vec4 top = floor((c00 * (256.0 - x) + c01 * x) * 0.5);
	vec4 bot = floor((c10 * (256.0 - x) + c11 * x) * 0.5);
	return floor((top * (256.0 - y) + bot * y) * (1.0 / 32768.0));
}

// The texture's level k at u and v, with its mirrored halves, as model3real3d.c's fetch and fetchLevel: level 0
// is the sheet's texels in a line, wrapping as written; the others are in the sheet's mipmap areas, wrapping there.
vec4 texLevel(uint k, uint u, uint v) {
	u >>= k;
	v >>= k;
	uint pw = (32u << field(vA.x, TEX_WIDTH, 3u)) >> k, ph = (32u << field(vA.x, TEX_HEIGHT, 3u)) >> k;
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
	// left and right, then above and below, in the level's area, which starts at corner
	uvec4 at = uvec4(u1, u2, v1, v2), size = uvec4(pw, pw, ph, ph);
	at = mix(at, 2u * size - 1u - at, greaterThanEqual(at, size));
	at += uvec4(uvec2((field(vA.x, TEX_X, 6u) * 32u) >> k), uvec2((field(vA.x, TEX_Y, 5u) * 32u) >> k));
	uvec2 most = uvec2(2047u, 1023u) >> k;
	uvec2 corner = uvec2(2048u - (2048u >> k), 1024u - (1024u >> k) + field(vA.x, TEX_PAGE, 1u) * 1024u);
	uvec4 t;
	uvec2 next = k == 0u ? at.xy >> 11 : uvec2(0u);  // (past the sheet's side: on its next line)
	ivec2 x = ivec2(corner.x + (at.xy & most.x));
	t.x = texelFetch(sheets, ivec2(x.x, int(corner.y + ((at.z + next.x) & most.y))), 0).r;
	t.y = texelFetch(sheets, ivec2(x.y, int(corner.y + ((at.z + next.y) & most.y))), 0).r;
	t.z = texelFetch(sheets, ivec2(x.x, int(corner.y + ((at.w + next.x) & most.y))), 0).r;
	t.w = texelFetch(sheets, ivec2(x.y, int(corner.y + ((at.w + next.y) & most.y))), 0).r;
	return filtered(t, u, v);
}

// The texel with its detail texture, as model3real3d.c's texMicro
uint microTexel(uint u, uint v) {
	uint id = field(vA.y, 11u, 3u);
	uint x = (id & 2u) * 64u + (u & 127u), y = (id & 1u) * 128u + (id & 4u) * 64u + (v & 127u);
	return texelFetch(sheets, ivec2(int(x), int(y + (1u - field(vA.x, TEX_PAGE, 1u)) * 1024u)), 0).r;
}

vec4 micro(vec4 c, uint u, uint v) {
	uint least = field(vA.y, 15u, 2u);
	float f = (float(floatBitsToUint(vP.y)) * (1.0 / 4194304.0)) - vMicroK;
	if (field(vA.y, 14u, 1u) == 0u || !(f > 0.0)) {
		return c;
	}
	float k = floor(min(f * 128.0 / float(1u << least), 128.0));
	uint s = 1u << least;  // (1, 2, 4 or 8 bits: 2, 4, 16 or 256 times)
	u = (u << s) - 128u;
	v = (v << s) - 128u;
	uint u1 = u >> 8, v1 = v >> 8;
	vec4 b = filtered(uvec4(microTexel(u1, v1), microTexel(u1 + 1u, v1), microTexel(u1, v1 + 1u), microTexel(u1 + 1u, v1 + 1u)),
		u, v);
	return floor((c * (256.0 - k) + b * k) * (1.0 / 256.0));
}

// The texel at the pixel, as model3real3d.c's texFetch: the texture itself up close, else from two levels
vec4 texFetch() {
	readFormat();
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
	float f = float(g);
	return floor((texLevel(k, u, v) * (256.0 - f) + texLevel(k + 1u, u, v) * f) * (1.0 / 256.0));
}

// rgbaint_t's scale_imm_and_clamp (each channel times scale, over 256)
vec4 scaleImm(vec4 c, float scale) {
	return clamp(floor(c * scale * (1.0 / 256.0)), 0.0, 255.0);
}

// rgbaint_t's scale_and_clamp (each channel times the other's)
vec4 scaleBy(vec4 c, vec4 by) {
	return floor(c * by * (1.0 / 256.0));
}

vec4 bytes(uint c) {
	return vec4(0.0, vec3((uvec3(c) >> uvec3(16u, 8u, 0u)) & 255u));
}

// The triangle's fog at the pixel's w, as model3real3d.c's fogged: the start plus density times
// w (the pixel's own, 1 over its 1/w), held to 0 to 1, times the polygon's fog intensity, of the fog
// color in 256ths.
vec4 fogged(vec4 c) {
	if (!(vFog.z > 0.0 && (vFog.y != 0.0 || vFog.x > 0.0))) {
		return c;
	}
	float f = clamp(vFog.x + ((1.0 / vP.y) * vFog.y), 0.0, 1.0);
	float k = min(floor((f * vFog.z * 256.0) + 0.5), 256.0);
	return floor((c * (256.0 - k) + bytes(vFogColor) * k) * (1.0 / 256.0));
}

// The highlight at the pixel, 0 to 255 (its shape in the kind's word, from bit 8), as model3real3d.c's
float shineAt() {
	uint shape = field(vA.y, 8u, 3u);
	if (shape == 0u) {
		return 0.0;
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
	return floor(clamp(k, 0.0, 255.0));
}

vec4 addShine(vec4 c) {
	return vec4(c.x, min(c.yzw + shineAt(), vec3(255.0)));
}

vec4 out8(vec4 argb, float alpha) {
	argb = fogged(argb);
	return vec4(argb.yzw / 255.0, alpha);
}

// The pixel lit by in8 and fogged, with its viewport's spotlight as model3real3d.c's spotShaded
vec4 shade(vec4 c, float in8, float alpha) {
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
	vec4 o;
	uint bits = vSpotBits.x;
	if ((bits & 8u) != 0u && lobe > 0.0) {
		// (as a, r, g, b: red is bit 2, green 1, blue 0)
		vec3 light = vec3(in8) + vec3((bits & 4u) != 0u ? lobe * 255.0 : 0.0, (bits & 2u) != 0u ? lobe * 255.0 : 0.0,
			(bits & 1u) != 0u ? lobe * 255.0 : 0.0);
		vec3 l = floor(clamp(light, 0.0, 65535.0));
		o = vec4(c.x, min(floor(c.yzw * l * (1.0 / 256.0)), vec3(255.0)));
	} else {
		o = scaleImm(c, in8);
	}
	o = addShine(o);
	if (!(vFog.z > 0.0 && (vFog.y != 0.0 || vFog.x > 0.0))) {
		return vec4(o.yzw / 255.0, alpha);
	}
	float f = clamp(vFog.x + (z * vFog.y), 0.0, 1.0);
	float k = min(floor((f * vFog.z * 256.0) + 0.5), 256.0);
	vec3 sf = bytes(vSpotBits.y).yzw;
	vec3 fc = bytes(vFogColor).yzw;
	if ((bits & 16u) != 0u && on) {
		fc += e * sf;
	}
	vec3 fch = floor(min(fc + 0.5, vec3(255.0)));
	return vec4(floor((o.yzw * (256.0 - k) + fch * k) * (1.0 / 256.0)) / 255.0, alpha);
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
	float in8 = trunc(vIn);
	vec4 color = bytes(vA.z);
	if (kind == SOLID) {
		o = shade(color, in8, 1.0);
		return;
	}
	if (kind == SOLID_TRANS) {
		uint t = vA.w;
		uint trans = ((t << 3) | (t >> 2)) & 255u;
		o = shade(color, in8, onHalf(trans == 255u ? 255u : max(trans, uint(shineAt()))));
		return;
	}
	vec4 tx = texFetch();
	if (kind == TEX) {
		o = shade(tx, in8, 1.0);
	} else if (kind == COLORMOD) {
		o = shade(scaleBy(tx, color), in8, 1.0);
	} else if (kind == CONTOUR) {
		if (tx.x < 32.0) {
			discard;
		}
		o = shade(scaleBy(tx, color), in8, 1.0);
	} else {
		// the texel's alpha times the polygon's transparency in 32nds, as model3real3d.c's
		uint fa = ((field(vA.x, OWN_ALPHA, 1u) != 0u ? uint(tx.x) : 255u) * vA.w) >> 5;
		if (fa < 8u) {
			discard;
		}
		if (fa < 255u) {
			fa = max(fa, uint(shineAt()));
		}
		o = shade((vA.z & 0xffffffu) != 0xffffffu ? scaleBy(tx, color) : tx, in8, onHalf(fa));
	}
}
