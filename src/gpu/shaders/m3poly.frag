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

// The texel at the pixel, as model3real3d.c's texFetch, fetch, fetchLevel and texMicro: the texture itself up close,
// perhaps with its detail texture, else from one level or two. Level 0 is the sheet's texels in a line, wrapping as
// written; the others are in the sheet's mipmap areas, wrapping there. Each is a turn of one loop, so that the program
// has the reading and the blending once: written out for each case they made it several times as long, and slower.
vec4 texFetch() {
	readFormat();
	float intz = 1.0 / vP.y;
	uint u = toU32(vP.z * intz), v = toU32(vP.w * intz);
	uint wide = field(vA.x, TEX_WIDTH, 3u), high = field(vA.x, TEX_HEIGHT, 3u), page = field(vA.x, TEX_PAGE, 1u) * 1024u;
	float near = float(floatBitsToUint(vP.y)) * (1.0 / 4194304.0), lod = vLodK - near;
	uint levels = min(wide, high) + 4u, k = 0u, turns = 1u, least = field(vA.y, 15u, 2u);
	float part = 0.0;  // (of the second turn's, in 256ths)
	bool micro = false;
	if (!(lod > 0.0)) {
		float f = near - vMicroK;
		if (field(vA.y, 14u, 1u) != 0u && f > 0.0) {
			micro = true;
			turns = 2u;
			part = floor(min(f * 128.0 / float(1u << least), 128.0));
		}
	} else if (lod >= float(levels)) {
		k = levels;
	} else {
		k = uint(lod);
		int g = int((lod - float(k)) * 512.0) - 128;  // (only the fraction's middle half blends, as there)
		if (g >= 256) {
			k++;
		} else if (g > 0) {
			turns = 2u;
			part = float(g);
		}
	}
	vec4 c = vec4(0.0);
	for (uint turn = 0u; turn < turns; turn++) {
		uint uk, vk;
		ivec2 x;
		ivec4 y;  // the upper two texels' rows, then the lower two's
		if (micro && turn == 1u) {
			uint s = 1u << least;  // (1, 2, 4 or 8 bits: 2, 4, 16 or 256 times)
			uk = (u << s) - 128u;
			vk = (v << s) - 128u;
			uint id = field(vA.y, 11u, 3u);
			x = ivec2((id & 2u) * 64u + ((uvec2(uk >> 8) + uvec2(0u, 1u)) & 127u));
			y = ivec4((id & 1u) * 128u + (id & 4u) * 64u + ((uvec4(vk >> 8) + uvec4(0u, 0u, 1u, 1u)) & 127u) + 1024u - page);
		} else {
			uint l = k + turn;
			uk = u >> l;
			vk = v >> l;
			uvec2 size = uvec2(32u << wide, 32u << high) >> l;
			uvec2 mask = ((uvec2(32u << (wide + field(vA.x, MIRROR_U, 1u)), 32u << (high + field(vA.x, MIRROR_V, 1u)))) - 1u) >> l;
			uvec2 first = (uvec2(uk, vk) >> 8) & mask;
			uk -= 128u;  // (a texel's middle is half a texel in)
			vk -= 128u;
			uvec2 from = (uvec2(uk, vk) >> 8) & mask, to = (from + 1u) & mask;
			if (to.x == 0u && field(vA.y, 17u, 1u) != 0u) {
				from.x = first.x == 0u ? 0u : from.x;  // (its last texel not blended with its first, at either end)
				to.x = from.x;
			}
			if (to.y == 0u && field(vA.y, 18u, 1u) != 0u) {
				from.y = first.y == 0u ? 0u : from.y;
				to.y = from.y;
			}
			// left and right, then above and below, in the level's area, which starts at corner
			uvec4 at = uvec4(from.x, to.x, from.y, to.y), sizes = size.xxyy;
			at = mix(at, 2u * sizes - 1u - at, greaterThanEqual(at, sizes));
			at += uvec4(uvec2((field(vA.x, TEX_X, 6u) * 32u) >> l), uvec2((field(vA.x, TEX_Y, 5u) * 32u) >> l));
			uvec2 most = uvec2(2047u, 1023u) >> l;
			uvec2 corner = uvec2(2048u - (2048u >> l), 1024u - (1024u >> l) + page);
			uvec2 next = l == 0u ? at.xy >> 11 : uvec2(0u);  // (past the sheet's side: on its next line)
			x = ivec2(corner.x + (at.xy & most.x));
			y = ivec4(corner.y + ((at.zzww + next.xyxy) & most.y));
		}
		uvec4 t;
		t.x = texelFetch(sheets, ivec2(x.x, y.x), 0).r;
		t.y = texelFetch(sheets, ivec2(x.y, y.y), 0).r;
		t.z = texelFetch(sheets, ivec2(x.x, y.z), 0).r;
		t.w = texelFetch(sheets, ivec2(x.y, y.w), 0).r;
		vec4 b = filtered(t, uk, vk);
		c = turn == 0u ? b : floor((c * (256.0 - part) + b * part) * (1.0 / 256.0));
	}
	return c;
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
		c = shape > 1u ? c * c : c;
		c = shape > 2u ? c * c : c;
		c = shape > 3u ? c * c : c;
		k *= c;
	}
	return floor(clamp(k, 0.0, 255.0));
}

// The pixel lit by in8, with its highlight (shine), fogged, as model3real3d.c's fogged and, with its viewport's
// spotlight, spotShaded. The fog is the start plus density times w (the pixel's own, 1 over its 1/w), held to 0 to 1,
// times the polygon's fog intensity, of the fog color in 256ths.
vec3 shade(vec4 c, float in8, float shine) {
	float z = 1.0 / vP.y;
	uint bits = vSpotBits.x;
	vec3 fog = bytes(vFogColor).yzw;
	vec3 light = vec3(in8);
	bool lit = false;
	if (bits != 0u) {
		float d0 = z * uintBitsToFloat(vSpotBits.z);
		vec2 e2 = (vAt - vSpot.xy) / vSpot.zw;
		float e = max(1.0 - dot(e2, e2), 0.0);
		bool on = d0 >= vSpotRange.x;
		if (on && (bits & 8u) != 0u && vSpotRange.y > 0.0 && e > 0.0) {
			float d = min(vSpotRange.x + vSpotRange.y - d0, 0.0);
			float q = (d / (1.0 + vSpotRange.y)) - 1.0;
			float lobe = e / (q * q);
			if (lobe > 0.0) {
				lit = true;
				// (as r, g, b: red is bit 2, green 1, blue 0)
				light += vec3((bits & 4u) != 0u ? lobe * 255.0 : 0.0, (bits & 2u) != 0u ? lobe * 255.0 : 0.0,
					(bits & 1u) != 0u ? lobe * 255.0 : 0.0);
				light = floor(clamp(light, 0.0, 65535.0));
			}
		}
		if ((bits & 16u) != 0u && on) {
			fog = floor(min(fog + e * bytes(vSpotBits.y).yzw + 0.5, vec3(255.0)));
		}
	}
	vec3 rgb = lit ? min(floor(c.yzw * light * (1.0 / 256.0)), vec3(255.0)) : scaleImm(c, in8).yzw;
	rgb = min(rgb + shine, vec3(255.0));
	if (vFog.z > 0.0 && (vFog.y != 0.0 || vFog.x > 0.0)) {
		float f = clamp(vFog.x + (z * vFog.y), 0.0, 1.0);
		float k = min(floor((f * vFog.z * 256.0) + 0.5), 256.0);
		rgb = floor((rgb * (256.0 - k) + fog * k) * (1.0 / 256.0));
	}
	return rgb / 255.0;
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
	uint kind = vA.y & 255u, alpha = 255u;
	vec4 c = bytes(vA.z);
	if (kind == SOLID_TRANS) {
		alpha = ((vA.w << 3) | (vA.w >> 2)) & 255u;
	} else if (kind != SOLID) {
		vec4 tx = texFetch();
		if (kind == CONTOUR) {
			if (tx.x < 32.0) {
				discard;
			}
		} else if (kind == TEX_ALPHA) {
			// the texel's alpha times the polygon's transparency in 32nds, as model3real3d.c's
			alpha = ((field(vA.x, OWN_ALPHA, 1u) != 0u ? uint(tx.x) : 255u) * vA.w) >> 5;
			if (alpha < 8u) {
				discard;
			}
		}
		c = kind == TEX || (kind == TEX_ALPHA && (vA.z & 0xffffffu) == 0xffffffu) ? tx : scaleBy(tx, c);
	}
	float shine = shineAt();
	if (alpha < 255u) {
		alpha = max(alpha, uint(shine));
	}
	float a = onHalf(alpha);
	o = vec4(shade(c, trunc(vIn), shine), a);
}
