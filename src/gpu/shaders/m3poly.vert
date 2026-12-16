#version 450
// A Real3D triangle's corner (model3real3d.h's struct Model3Corner): its place in the field's pixels; its
// w, 1/w, u/w and v/w; its intensity; and the triangle's words. The GPU's w is 1, so all of them are
// carried across the triangle in straight lines in screen space, as MAME's renderer carries them.
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec4 aP;
layout(location = 2) in float aIn;
layout(location = 3) in uvec4 aA;
layout(location = 0) out vec4 vP;
layout(location = 1) out float vIn;
layout(location = 2) flat out uvec4 vA;

layout(push_constant) uniform Constants {
	vec4 screen;
} c;

void main() {
	gl_Position = vec4(aPos * c.screen.xy - 1.0, 0.5, 1.0);
	vP = aP;
	vIn = aIn;
	vA = aA;
}
