#version 450
// A Real3D triangle's corner (model3real3d.h's struct Model3Corner): its place in the field's
// pixels; its w, 1/w, u/w and v/w; its intensity; the triangle's words; and its fog. The GPU's w is
// 1, so all of them are carried across the triangle in straight lines in screen space, as MAME's
// renderer carries them.
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec4 aP;
layout(location = 2) in vec3 aIn;  // (and the highlight's cosine and brightness)
layout(location = 3) in uvec4 aA;
layout(location = 4) in vec3 aFog;
layout(location = 5) in uvec4 aFogColor;  // (and the spotlight's bits and fog color)
layout(location = 6) in vec4 aSpot;
layout(location = 7) in vec4 aSpotRange;  // (and the levels of detail)
layout(location = 0) out vec4 vP;
layout(location = 1) out float vIn;
layout(location = 2) flat out uvec4 vA;
layout(location = 3) flat out vec3 vFog;
layout(location = 4) flat out uint vFogColor;
layout(location = 5) out vec2 vAt;
layout(location = 6) flat out vec4 vSpot;
layout(location = 7) flat out vec2 vSpotRange;
layout(location = 8) flat out uvec3 vSpotBits;
layout(location = 9) flat out float vLodK;
layout(location = 10) out float vCosine;
layout(location = 11) flat out float vShineK;
layout(location = 12) flat out float vMicroK;

layout(push_constant) uniform Constants {
	vec4 screen;
} c;

void main() {
	gl_Position = vec4(aPos * c.screen.xy - 1.0, 0.5, 1.0);
	vP = aP;
	vIn = aIn.x;
	vA = aA;
	vFog = aFog;
	vFogColor = aFogColor.x;
	vAt = aPos;
	vSpot = aSpot;
	vSpotRange = aSpotRange.xy;
	vLodK = aSpotRange.z;
	vMicroK = aSpotRange.w;
	vCosine = aIn.y;
	vShineK = aIn.z;
	vSpotBits = aFogColor.yzw;
}
