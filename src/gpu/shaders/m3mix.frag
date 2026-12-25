#version 450
// The 3D's picture from its pixels as drawn (m3poly.frag), a translucent polygon's on half of a
// checkerboard: each pixel blended with its neighbours, as model3real3d.c's mixRow, over the fog layer.
// Then the polygons' edges smoothed, as its smoothRow. Premultiplied, its alpha what it leaves of the layers behind.
layout(location = 0) in vec2 vAt;
layout(location = 0) out vec4 o;
layout(set = 0, binding = 0) uniform sampler2D drawn;
layout(set = 0, binding = 1) uniform sampler2D edges;  // each pixel's nearest side (m3poly.frag's edgeCode)
layout(push_constant) uniform Constants {
	vec4 fill;  // the fog layer: its premultiplied color and cover
	vec4 rect;  // and its rectangle: left, top, right and bottom, in the picture's pixels
	vec4 smoothing;  // x: whether edges are smoothed
} c;

// What is behind at a pixel nothing translucent is on: the polygon there, or the fog layer, or nothing
vec4 solid(ivec2 p, vec4 d) {
	if (d.a > 0.0) {
		return vec4(d.rgb, 1.0);
	}
	vec2 at = vec2(p) + 0.5;
	return all(greaterThan(at, c.rect.xy)) && all(lessThan(at, c.rect.zw)) ? c.fill : vec4(0.0);
}

bool clear(vec4 d) {
	return d.a > 0.0 && d.a < 0.999;
}

uint edgeOf(ivec2 p) {
	return uint(texelFetch(edges, p, 0).r * 255.0 + 0.5);
}

const ivec2 way[4] = ivec2[](ivec2(-1, 0), ivec2(1, 0), ivec2(0, -1), ivec2(0, 1));

// A pixel (mixed: r) whose side is under half a pixel off is partly its neighbour's that way; one half a pixel
// or more off a neighbour's side is partly that neighbour's. None beside a translucent pixel.
vec4 smoothed(ivec2 p, ivec2 size, vec4 r) {
	uint own = edgeOf(p), dist = own & 63u;
	uint by[4];
	bool any4 = own != 0u && dist < 32u;
	for (int i = 0; i < 4; i++) {
		ivec2 n = p + way[i];
		uint e = all(greaterThanEqual(n, ivec2(0))) && all(lessThan(n, size)) ? edgeOf(n) : 0u;
		// (the neighbour's way back here: left for right, above for below)
		by[i] = (e >> 6) == (uint(i) ^ 1u) && (e & 63u) > 32u ? (e & 63u) - 32u : 0u;
		any4 = any4 || by[i] != 0u;
	}
	if (!any4) {
		return r;
	}
	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			ivec2 n = p + ivec2(x, y);
			if (all(greaterThanEqual(n, ivec2(0))) && all(lessThan(n, size)) && clear(texelFetch(drawn, n, 0))) {
				return r;
			}
		}
	}
	if (own != 0u && dist < 32u) {
		ivec2 n = p + way[own >> 6];
		if (all(greaterThanEqual(n, ivec2(0))) && all(lessThan(n, size))) {
			r = mix(r, solid(n, texelFetch(drawn, n, 0)), float(32u - dist) / 62.0);
		}
	}
	for (int i = 0; i < 4; i++) {
		if (by[i] != 0u) {
			ivec2 n = p + way[i];
			r = mix(r, solid(n, texelFetch(drawn, n, 0)), float(by[i]) / 62.0);
		}
	}
	return r;
}

void main() {
	ivec2 p = ivec2(gl_FragCoord.xy), size = textureSize(drawn, 0);
	vec4 d = texelFetch(drawn, p, 0);
	const ivec2 next[4] = ivec2[](ivec2(-1, 0), ivec2(1, 0), ivec2(0, -1), ivec2(0, 1));
	vec4 over = vec4(0.0), under = vec4(0.0);
	float overs = 0.0, unders = 0.0;
	for (int i = 0; i < 4; i++) {
		ivec2 n = p + next[i];
		if (any(lessThan(n, ivec2(0))) || any(greaterThanEqual(n, size))) {
			continue;
		}
		vec4 e = texelFetch(drawn, n, 0);
		if (clear(e)) {
			over += e;
			overs += 1.0;
		} else {
			under += solid(n, e);
			unders += 1.0;
		}
	}
	vec4 r;
	if (clear(d)) {
		if (overs == 0.0) {
			vec4 b = under / max(unders, 1.0);
			r = vec4(d.rgb * d.a + b.rgb * (1.0 - d.a), d.a + b.a * (1.0 - d.a));
		} else {
			// (the two halves' polygons on each other: both, by their alphas)
			vec4 n = over / overs;
			bool first = ((p.x + p.y) & 1) != 0;
			vec4 a = first ? d : n, b = first ? n : d;
			r = vec4(mix(a.rgb, b.rgb, (b.a + 1.0 - a.a) * 0.5), 1.0);
		}
	} else {
		r = solid(p, d);
		if (overs >= 2.0) {
			vec4 f = over / overs;
			r = vec4(f.rgb * f.a + r.rgb * (1.0 - f.a), f.a + r.a * (1.0 - f.a));
		}
	}
	if (c.smoothing.x > 0.0) {
		r = smoothed(p, size, r);
	}
	o = vec4(r.rgb, 1.0 - r.a);
}
