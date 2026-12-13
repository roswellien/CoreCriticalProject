#version 450
#extension GL_GOOGLE_include_directive : require
// Ours (#1006, prototype): displaced ground points for the sun shadow map,
// computed like native_ground.tese.
#include "ground_tessellation.glsl"
// Vulkan's tessellation domain origin is upper-left, so "cw" keeps the
// patch's own winding (OpenGL would need "ccw").
layout(triangles, fractional_odd_spacing, cw) in;
layout(location=0) in vec3 patchPosition[];
layout(location=1) in vec3 patchNormal[];
layout(location=2) in vec2 patchUv[];
layout(set=0,binding=0) uniform sampler2D groundHeights;
layout(push_constant) uniform ShadowPush { vec4 row0; vec4 row1; vec4 row2; vec4 eye; } caster;

void main() {
    vec3 b = gl_TessCoord;
    vec3 corners[3] = vec3[3](patchPosition[0], patchPosition[1], patchPosition[2]);
    vec3 normals[3] = vec3[3](patchNormal[0], patchNormal[1], patchNormal[2]);
    vec2 uvs[3] = vec2[3](patchUv[0], patchUv[1], patchUv[2]);
    precise vec3 flatPosition = groundInterpolate3(corners, corners, b);
    vec3 normal = normalize(groundInterpolate3(corners, normals, b));
    vec2 uv = groundInterpolate2(corners, uvs, b);
    precise float distance = length(flatPosition - caster.eye.xyz);
    float amplitude = kGroundMaxDisplacement * groundMoveWeight(normals, b) *
                      groundDistanceFade(distance);
    vec4 p = vec4(flatPosition + normal * (amplitude * groundHeight(groundHeights, uv)), 1.0);
    gl_Position = vec4(dot(caster.row0, p), dot(caster.row1, p), dot(caster.row2, p), 1.0);
}
