#version 450
#extension GL_GOOGLE_include_directive : require
// A polygon's pixel, as model2video.c's drawTex and drawSolid make it (MAME's model2rd.ipp): the texture's
// level from 1/z, bilinear from the 4-bit texels with the sheets' layout and their wrap, mirror and clamp,
// blended with the next level or the micro texture, translucent texels dropped, then the luma table and
// the polygon's color's shade. Pixels outside the polygon's viewport, and every other one of a checkered
// polygon, are dropped; the stencil keeps the first polygon drawn on a pixel.
layout(location = 0) in vec3 vP;
layout(location = 1) flat in uvec4 vA;
layout(location = 2) flat in uvec4 vB;
layout(location = 0) out vec4 o;

// The two sheets as the board stores them, 32-bit words, sheet 0 in rows 0-511 and sheet 1 in 512-1023;
// the luma table, a byte a word (256 by 128); each color's 64 shades (64 by 1024).
layout(set = 0, binding = 0) uniform usampler2D sheets;
layout(set = 0, binding = 1) uniform usampler2D lumaTable;
layout(set = 0, binding = 2) uniform sampler2D colors;

#include "m2poly.glsl"

// model2video.h's M2_TEX_ bits
const uint WRAP_X = 6u, WRAP_Y = 7u, MIRROR_X = 8u, MIRROR_Y = 9u, MICRO = 10u, MICRO_LOD = 11u, SHEET = 13u, CHECKER = 14u,
	RENDERER = 15u;

const uint logTable[128] = uint[](
	0u, 2u, 5u, 8u, 11u, 14u, 16u, 19u, 22u, 25u, 27u, 30u, 33u, 35u, 38u, 40u,
	43u, 46u, 48u, 51u, 53u, 56u, 58u, 61u, 63u, 65u, 68u, 70u, 73u, 75u, 77u, 80u,
	82u, 84u, 87u, 89u, 91u, 93u, 96u, 98u, 100u, 102u, 104u, 106u, 109u, 111u, 113u, 115u,
	117u, 119u, 121u, 123u, 125u, 127u, 129u, 132u, 134u, 136u, 138u, 140u, 141u, 143u, 145u, 147u,
	149u, 151u, 153u, 155u, 157u, 159u, 161u, 162u, 164u, 166u, 168u, 170u, 172u, 173u, 175u, 177u,
	179u, 181u, 182u, 184u, 186u, 188u, 189u, 191u, 193u, 194u, 196u, 198u, 200u, 201u, 203u, 205u,
	206u, 208u, 209u, 211u, 213u, 214u, 216u, 218u, 219u, 221u, 222u, 224u, 225u, 227u, 229u, 230u,
	232u, 233u, 235u, 236u, 238u, 239u, 241u, 242u, 244u, 245u, 247u, 248u, 250u, 251u, 253u, 254u);

int fastLog2(float value) {
	if (value < 0.0) {
		return 0;
	}
	uint ival = floatBitsToUint(value) >> 16;
	int e = int(ival >> 7) - 127;
	return int((uint(e) << 8) | logTable[ival & 127u]);
}

// A float to an int as x86 converts it: out of range, or NaN, gives the lowest int.
int toInt(float f) {
	return f >= -2147483648.0 && f < 2147483648.0 ? int(f) : int(0x80000000u);
}

uint lerp(uint x, uint y, uint a) {
	return (x + (((y - x) * a) >> 8)) & 0x00ff00ffu;
}

uint sheetWord(uint sheet, uint i) {
	i &= 0x7ffffu;
	return texelFetch(sheets, ivec2(int(i & 1023u), int((i >> 10) + sheet * 512u)), 0).r;
}

uint bit(uint w, uint b) {
	return (w >> b) & 1u;
}

uint fetchBilinear(int level, int u, int vv, bool translucent) {
	uint texW, texH, texX, texY, sheet;
	if (level == -1) {
		texW = 128u;
		texH = 128u;
		texX = vA.z & 0xffffu;
		texY = vA.z >> 16;
		sheet = bit(vA.x, SHEET) ^ 1u;
		uint shift = 1u << ((vA.x >> MICRO_LOD) & 3u);
		u = int(uint(u) << shift);
		vv = int(uint(vv) << shift);
	} else {
		texW = (32u << (vA.x & 7u)) >> uint(level);
		texH = (32u << ((vA.x >> 3) & 7u)) >> uint(level);
		texX = (((vA.y & 0xffffu) - 2048u) >> uint(level)) & 2047u;
		texY = (((vA.y >> 16) - 1024u) >> uint(level)) & 1023u;
		sheet = bit(vA.x, SHEET) ^ (uint(level) & 1u);
		u >>= level;
		vv >>= level;
	}
	if (bit(vA.x, MIRROR_X) != 0u && (u & int(texW << 8)) != 0) {
		u = ~u;
	}
	if (bit(vA.x, MIRROR_Y) != 0u && (vv & int(texH << 8)) != 0) {
		vv = ~vv;
	}
	u -= 0x80;
	vv -= 0x80;
	uint ufrac = uint(u) & 0xffu;
	uint vfrac = uint(vv) & 0xffu;
	uint u0 = uint(u >> 8) & (texW - 1u);
	uint u1 = (u0 + 1u) & (texW - 1u);
	uint v0 = uint(vv >> 8) & (texH - 1u);
	uint v1 = (v0 + 1u) & (texH - 1u);
	if (bit(vA.x, WRAP_X) == 0u && u1 == 0u) {
		if (ufrac >= 0x80u) {
			u0 = u1;
			u1++;
			ufrac = 0u;
		} else {
			u1 = u0;
			u0--;
			ufrac = 0x100u;
		}
	}
	if (bit(vA.x, WRAP_Y) == 0u && v1 == 0u) {
		if (vfrac >= 0x80u) {
			v0 = 0u;
			v1++;
			vfrac = 0u;
		} else {
			v1 = v0;
			v0--;
			vfrac = 0x100u;
		}
	}
	int x0 = int(texX + u0), x1 = int(texX + u1);
	int y0 = int(texY + v0), y1 = int(texY + v1);
	uint flip0 = x0 >= 1024 ? 0x40000u : 0u, flip1 = x1 >= 1024 ? 0x40000u : 0u;
	uint col0 = uint((x0 >= 1024 ? x0 - 1024 : x0) / 2), col1 = uint((x1 >= 1024 ? x1 - 1024 : x1) / 2);
	uint row0 = uint((y0 / 2) * 512), row1 = uint((y1 / 2) * 512);
	uint colShift0 = (col0 & 1u) * 16u + ((u0 & 1u) != 0u ? 0u : 4u), colShift1 = (col1 & 1u) * 16u + ((u1 & 1u) != 0u ? 0u : 4u);
	uint rowShift0 = (v0 & 1u) != 0u ? 0u : 8u, rowShift1 = (v1 & 1u) != 0u ? 0u : 8u;
	uint t00 = ((sheetWord(sheet, ((row0 ^ flip0) + col0) >> 1) >> (colShift0 + rowShift0)) & 0x0fu) << 4;
	uint t01 = ((sheetWord(sheet, ((row0 ^ flip1) + col1) >> 1) >> (colShift1 + rowShift0)) & 0x0fu) << 4;
	uint t10 = ((sheetWord(sheet, ((row1 ^ flip0) + col0) >> 1) >> (colShift0 + rowShift1)) & 0x0fu) << 4;
	uint t11 = ((sheetWord(sheet, ((row1 ^ flip1) + col1) >> 1) >> (colShift1 + rowShift1)) & 0x0fu) << 4;
	if (translucent) {
		if (t00 != 0xf0u) t00 |= 0x00800000u;
		if (t01 != 0xf0u) t01 |= 0x00800000u;
		if (t10 != 0xf0u) t10 |= 0x00800000u;
		if (t11 != 0xf0u) t11 |= 0x00800000u;
		if (t00 == 0xf0u) t00 = t01 & 0xffu;
		if (t01 == 0xf0u) t01 = t00 & 0xffu;
		if (t10 == 0xf0u) t10 = t11 & 0xffu;
		if (t11 == 0xf0u) t11 = t10 & 0xffu;
	}
	uint t0x = lerp(t00, t01, ufrac);
	uint t1x = lerp(t10, t11, ufrac);
	if (translucent) {
		if (t0x == 0xf0u) t0x = t1x & 0xffu;
		if (t1x == 0xf0u) t1x = t0x & 0xffu;
	}
	return lerp(t0x, t1x, vfrac);
}

void main() {
	ivec2 at = ivec2(floor(gl_FragCoord.xy / c.scale));
	if (at.x < int(vB.x & 0xffffu) || at.x > int(vB.x >> 16) || at.y < int(vB.y & 0xffffu) || at.y > int(vB.y >> 16)) {
		discard;
	}
	if (bit(vA.x, CHECKER) != 0u && ((at.x ^ at.y) & 1) == 0) {
		discard;
	}
	uint renderer = (vA.x >> RENDERER) & 3u;
	int color = int(vB.z & 0xffffu);
	if ((renderer & 2u) == 0u) {
		o = vec4(texelFetch(colors, ivec2(int(vB.w >> 2), color), 0).rgb, 1.0);
		return;
	}
	bool translucent = (renderer & 1u) != 0u;
	float ooz = vP.x;
	float z = 1.0 / ooz;
	int mml = -int(vA.w) + fastLog2(z);
	int maxLevel = 4 + int(min(vA.x & 7u, (vA.x >> 3) & 7u));
	int level = clamp(mml >> 7, 0, maxLevel);
	int u = toInt(vP.y * z * 256.0);
	int vv = toInt(vP.z * z * 256.0);
	uint t = fetchBilinear(level, u, vv, translucent);
	if (mml > 0 && level < maxLevel) {
		uint t2 = fetchBilinear(level + 1, u, vv, translucent);
		t = lerp(t, t2, uint((mml & 127) << 1));
	} else if (bit(vA.x, MICRO) != 0u && mml < 0) {
		uint t2 = fetchBilinear(-1, u, vv, translucent);
		int frac = (-mml) >> int((vA.x >> MICRO_LOD) & 3u);
		t = lerp(t, t2, uint(min(frac, 127)));
	}
	if (translucent) {
		if (t < 0x00400000u) {
			discard;
		}
		t &= 0xffu;
	}
	uint lumaAt = ((vB.z >> 16) + (t >> 1)) & 0x7fffu;
	uint luma = texelFetch(lumaTable, ivec2(int(lumaAt & 255u), int(lumaAt >> 8)), 0).r * (vB.w & 0xffu) / 256u;
	o = vec4(texelFetch(colors, ivec2(int(min(luma, 0x3fu)), color), 0).rgb, 1.0);
}
