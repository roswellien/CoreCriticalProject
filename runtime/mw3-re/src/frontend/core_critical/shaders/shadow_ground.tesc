#version 450
#extension GL_GOOGLE_include_directive : require
// Ours (#1006, prototype): the ground's tessellation factors for the sun
// shadow map, by the same rule as the visible pass (native_ground.tesc) with
// the camera given in the caster's own space, so the shadow comes from the
// same displaced surface.
#include "ground_tessellation.glsl"
layout(vertices=3) out;
layout(location=0) in vec3 cornerPosition[];
layout(location=1) in vec3 cornerNormal[];
layout(location=2) in vec2 cornerUv[];
layout(location=0) out vec3 patchPosition[];
layout(location=1) out vec3 patchNormal[];
layout(location=2) out vec2 patchUv[];
// row0-2: caster space to sun clip space; eye.xyz: the camera in caster space.
layout(push_constant) uniform ShadowPush { vec4 row0; vec4 row1; vec4 row2; vec4 eye; } caster;

float edgeFactor(int first, int second) {
    precise vec3 middle = (cornerPosition[first] + cornerPosition[second]) * 0.5;
    precise float distance = length(middle - caster.eye.xyz);
    precise float edgeLength = length(cornerPosition[first] - cornerPosition[second]);
    return groundEdgeFactor(edgeLength, distance);
}

void main() {
    patchPosition[gl_InvocationID] = cornerPosition[gl_InvocationID];
    patchNormal[gl_InvocationID] = cornerNormal[gl_InvocationID];
    patchUv[gl_InvocationID] = cornerUv[gl_InvocationID];
    if (gl_InvocationID != 0)
        return;
    gl_TessLevelOuter[0] = edgeFactor(1, 2);
    gl_TessLevelOuter[1] = edgeFactor(2, 0);
    gl_TessLevelOuter[2] = edgeFactor(0, 1);
    gl_TessLevelInner[0] =
        max(gl_TessLevelOuter[0], max(gl_TessLevelOuter[1], gl_TessLevelOuter[2]));
}
