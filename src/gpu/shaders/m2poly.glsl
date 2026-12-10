// What m2gpu.c's polygon programs share. The push constants: 2 over the field's width and height (in its
// own pixels), then how many of the GPU's pixels a field pixel is across.
layout(push_constant) uniform Constants {
	vec4 screen;
	float scale;
} c;
