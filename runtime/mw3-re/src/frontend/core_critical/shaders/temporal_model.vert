#version 450
#extension GL_GOOGLE_include_directive : require
// Temporal moving-GPU-model vertex shader (FidelityFX P3a, #1199).
// Reproduces native_geometry.vert's exact current clip position, clip distances,
// radial eye, and vertex attributes so depth equality with the main world pass
// holds, while exporting the perspective-correct previous world position from
// the previous drawn frame's model-to-world transform and optional skin bones.
#include "prepared_skinning.glsl"

layout(set = 1, binding = 0, std140) uniform TemporalObjectUniform {
    vec4 prevWorld0;
    vec4 prevWorld1;
    vec4 prevWorld2;
    uvec4 skin; // x = currBoneOffset, y = geomWordOffset, z = skinned, w = prevBoneOffset
    uvec4 meta; // x = pomObjectId (0 = non-POM, >=2 = per-frame POM object ID)
} obj;

layout(set = 1, binding = 1, std430) readonly buffer SkinGeometry { uint geometryWords[]; };
layout(set = 1, binding = 2, std430) readonly buffer CurrSkinPalette { SkinBone currBones[]; };
layout(set = 1, binding = 3, std430) readonly buffer PrevSkinPalette { SkinBone prevBones[]; };

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 uv;

layout(location = 0) out vec2 uvPerspective;
layout(location = 1) noperspective out vec2 uvAffine;
layout(location = 2) out vec4 colorSmooth;
layout(location = 3) flat out vec4 colorFlat;
layout(location = 4) out vec4 specularSmooth;
layout(location = 5) flat out vec4 specularFlat;
layout(location = 11) out vec4 radialEye;
layout(location = 12) out vec3 radialScreen;
layout(location = 13) out vec3 prevWorldPos;
layout(location = 14) flat out uint temporalObjectId;

layout(push_constant) uniform ModelPush {
    vec4 target;
    vec4 fogColor;
    vec4 factor;
    uvec4 mode;
    vec4 camera0;
    vec4 camera1;
    vec4 camera2;
    vec4 projection;
} draw;

void main() {
    vec3 currLocal = position;
    vec3 currNormal = normal;
    vec3 prevLocal = position;
    if (obj.skin.z != 0u) {
        uint bone = geometryWords[obj.skin.y + uint(gl_VertexIndex)];
        skinVertex(currBones[obj.skin.x + bone], currLocal, currNormal);
        vec4 p0 = vec4(position, 1.0);
        SkinBone pb = prevBones[obj.skin.w + bone];
        prevLocal = vec3(dot(pb.world[0], p0), dot(pb.world[1], p0), dot(pb.world[2], p0));
    }
    vec4 p = vec4(currLocal, 1.0);
    vec3 camera = vec3(dot(draw.camera0, p), dot(draw.camera1, p), dot(draw.camera2, p));
    float w = camera.z / draw.target.z;
    vec2 centre = (draw.projection.zw + vec2(0.5)) / draw.target.xy * 2.0 - 1.0;
    vec2 clipXY = camera.xy * draw.projection.xy / draw.target.xy * 2.0 + centre * w;
    gl_Position = vec4(clipXY, 1.0, w);
    radialScreen = gl_Position.xyw;
    radialEye = vec4(camera, float(draw.mode.x >> 16));
    gl_ClipDistance[0] = camera.z - max(draw.target.z, draw.factor.a);
    gl_ClipDistance[1] = draw.target.w - camera.z;
    gl_PointSize = 1.0;
    uvPerspective = uvAffine = uv;
    float alpha = 1.0;
    if ((draw.mode.x & 256u) != 0u) alpha = uintBitsToFloat(draw.mode.w);
    colorSmooth = colorFlat = vec4((draw.mode.x & 4u) != 0u ? vec3(1.0) : draw.factor.rgb, alpha);
    specularSmooth = specularFlat = vec4(0.0, 0.0, 0.0, 1.0);
    vec4 pPrev = vec4(prevLocal, 1.0);
    prevWorldPos = vec3(dot(obj.prevWorld0, pPrev), dot(obj.prevWorld1, pPrev), dot(obj.prevWorld2, pPrev));
    temporalObjectId = obj.meta.x;
}
