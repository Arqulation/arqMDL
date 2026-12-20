#version 450
// A picture over the target, a field pixel to a block of the GPU's: all of it (mode 0), only where it has
// alpha (1: the polygons' picture), or only where it has none (2: the front tile layers, 0xff000000 where
// none is drawn); or premultiplied, its alpha what it leaves of the target (3, blended by the caller).
layout(location = 0) in vec2 vAt;
layout(location = 0) out vec4 o;
layout(set = 0, binding = 0) uniform sampler2D picture;
layout(push_constant) uniform Constants {
	uint mode;
} c;

void main() {
	vec4 p = texture(picture, vAt);
	if ((c.mode == 1u && p.a < 0.5) || (c.mode == 2u && p.a > 0.5)) {
		discard;
	}
	o = vec4(p.rgb, c.mode == 3u ? p.a : 1.0);
}
