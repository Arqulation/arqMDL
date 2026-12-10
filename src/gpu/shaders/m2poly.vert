#version 450
#extension GL_GOOGLE_include_directive : require
// A polygon's corner (model2video.h's struct Model2Corner): its place in the field's pixels, its 1/z, u/z
// and v/z, and the polygon's words. w is 1, so the GPU carries 1/z, u/z and v/z across the triangle in
// straight lines, as MAME's renderer does.
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec3 aP;
layout(location = 2) in uvec4 aA;
layout(location = 3) in uvec4 aB;
layout(location = 0) out vec3 vP;
layout(location = 1) flat out uvec4 vA;
layout(location = 2) flat out uvec4 vB;

#include "m2poly.glsl"

void main() {
	gl_Position = vec4(aPos * c.screen.xy - 1.0, 0.5, 1.0);
	vP = aP;
	vA = aA;
	vB = aB;
}
