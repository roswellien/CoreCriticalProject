#version 450
#extension GL_GOOGLE_include_directive : require
// Ours (#1006, prototype): places, displaces and projects the tessellated
// ground. The outputs and their projection match native_geometry.vert, so the
// lit fragment shader (sun_scene.frag) draws it like any native geometry.
#include "ground_tessellation.glsl"
// Vulkan's tessellation domain origin is upper-left, so "cw" keeps the
// patch's own winding (OpenGL would need "ccw").
layout(triangles, fractional_odd_spacing, cw) in;
layout(location=0) in vec3 patchPosition[];
layout(location=1) in vec3 patchNormal[];
layout(location=2) in vec2 patchUv[];
layout(location=11) out vec4 radialEye;
layout(location=12) out vec3 radialScreen;
layout(location=0) out vec2 uvPerspective;
layout(location=1) noperspective out vec2 uvAffine;
layout(location=2) out vec4 colorSmooth;
layout(location=3) flat out vec4 colorFlat;
layout(location=4) out vec4 specularSmooth;
layout(location=5) flat out vec4 specularFlat;
layout(location=6) out vec3 worldNormal;
layout(location=7) out vec3 worldPosition;
layout(location=8) out vec3 shadowPosition;
layout(location=9) noperspective out vec2 screenPos;
layout(location=10) out vec4 fogFactors;
layout(set=1,binding=0,std140) uniform SunLighting {
    vec4 normal0; vec4 normal1; vec4 normal2;
    vec4 direction; vec4 sunColor; vec4 ambient;
    vec4 projection; vec4 extra;
    vec4 surfaceParameters; vec4 surfaceEye;
    vec4 world0; vec4 world1; vec4 world2;
    vec4 shadow0; vec4 shadow1; vec4 shadow2; vec4 shadowParams;
    vec4 skyEye; vec4 skyTint; vec4 skyGlow; vec4 skyGrade; vec4 skyBlend;
    vec4 detail; vec4 detailMotion;
    vec4 weather; vec4 weatherFog;
    vec4 emissionParams; vec4 emissionRegions[32];
    vec4 geometryFog0; vec4 geometryFog1;
    uvec4 tiledLights;
    vec4 pomParams; vec4 pomUV; vec4 pomAtlas;
    uvec4 pomPolicy;
    vec4 hemisphere;
    uvec4 skin;
} sun;
// The ground height image of this draw's patches (terrain detail sidecar).
layout(set=2,binding=2) uniform sampler2D groundHeights;
layout(push_constant) uniform ModelPush {
    vec4 target; vec4 fogColor; vec4 factor; uvec4 mode;
    vec4 camera0; vec4 camera1; vec4 camera2; vec4 projection;
} draw;

vec3 cameraSpace(vec3 position) {
    vec4 p = vec4(position, 1.0);
    return vec3(dot(draw.camera0, p), dot(draw.camera1, p), dot(draw.camera2, p));
}

void main() {
    vec3 b = gl_TessCoord;
    vec3 corners[3] = vec3[3](patchPosition[0], patchPosition[1], patchPosition[2]);
    vec3 normals[3] = vec3[3](patchNormal[0], patchNormal[1], patchNormal[2]);
    vec2 uvs[3] = vec2[3](patchUv[0], patchUv[1], patchUv[2]);
    precise vec3 flatPosition = groundInterpolate3(corners, corners, b);
    vec3 normal = normalize(groundInterpolate3(corners, normals, b));
    vec2 uv = groundInterpolate2(corners, uvs, b);
    precise float distance = length(cameraSpace(flatPosition));
    float amplitude = kGroundMaxDisplacement * groundMoveWeight(normals, b) *
                      groundDistanceFade(distance);
    precise vec3 localPosition = flatPosition + normal * (amplitude * groundHeight(groundHeights, uv));
    vec3 localNormal = groundShadingNormal(groundHeights, corners, uvs, uv, normal, amplitude);

    // The rest matches native_geometry.vert.
    vec4 p = vec4(localPosition, 1.0);
    vec3 camera = cameraSpace(localPosition);
    worldPosition = vec3(dot(sun.world0, p), dot(sun.world1, p), dot(sun.world2, p));
    worldNormal = vec3(dot(sun.normal0.xyz, localNormal), dot(sun.normal1.xyz, localNormal),
                       dot(sun.normal2.xyz, localNormal));
    shadowPosition = worldPosition;
    float w = camera.z / draw.target.z;
    vec2 centre = (draw.projection.zw + vec2(0.5)) / draw.target.xy * 2.0 - 1.0;
    vec2 clipXY = camera.xy * draw.projection.xy / draw.target.xy * 2.0 + centre * w;
    gl_Position = vec4(clipXY, 1.0, w);
    radialScreen = gl_Position.xyw;
    radialEye = vec4(camera, float(draw.mode.x >> 16));
    gl_ClipDistance[0] = camera.z - max(draw.target.z, draw.factor.a);
    gl_ClipDistance[1] = draw.target.w - camera.z;
    screenPos = clipXY / max(w, 1e-20);
    uvPerspective = uvAffine = uv;
    colorSmooth = colorFlat = vec4((draw.mode.x & 4u) != 0u ? vec3(1.0) : draw.factor.rgb, 1.0);
    fogFactors = vec4(0.0, 0.0, 0.0, 1.0);
    if (sun.geometryFog1.z > 0.5) {
        fogFactors.x = (length(camera.xz) - sun.geometryFog0.x) * sun.geometryFog0.y;
        fogFactors.y = 1.0 - (worldPosition.y - sun.geometryFog0.z) * sun.geometryFog0.w;
    }
    fogFactors.z = (length(camera.xz) - sun.geometryFog1.x) * sun.geometryFog1.y;
    specularSmooth = specularFlat = vec4(0.0, 0.0, 0.0, 1.0);
}
