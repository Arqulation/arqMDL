#version 450
// One triangle over the whole target, with the field's coordinates (0 to 1 across it) for m2layer.frag.
layout(location = 0) out vec2 vAt;

void main() {
	vec2 at = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	vAt = at;
	gl_Position = vec4(at * 2.0 - 1.0, 0.0, 1.0);
}
