#version 450
#extension GL_GOOGLE_include_directive : require
// Depth-tested static-scenery ownership pass (FidelityFX P2b, #107).
// Shares vertex shaders, layouts, and push constants with the main world pass
// so depth comparison, jittered viewport, scissor, radial range discard, and
// alpha-test discard match known static draws. Unknown alpha/displacement
// paths conservatively invalidate their whole projected triangle footprint.
#include "radial_visibility.glsl"
layout(constant_id = 0) const float kOwnerValue = 0.0;
layout(location=11) in vec4 radialEye;
#ifdef MW34_TEMPORAL_OBJECT
layout(location=13) in vec3 prevWorldPos;
layout(location=14) flat in uint temporalObjectId;
#endif
layout(location=0) in vec2 uvPerspective;
layout(location=1) noperspective in vec2 uvAffine;
layout(location=2) in vec4 colorSmooth;
layout(location=3) flat in vec4 colorFlat;
layout(location=4) in vec4 specularSmooth;
layout(location=5) flat in vec4 specularFlat;
layout(set=0,binding=0) uniform sampler2D image;
layout(location=0) out float outOwner;
layout(location=1) out vec4 outPrevPos;
layout(push_constant) uniform Push {
    vec4 target;
    vec4 fogColor;
    vec4 factor;
    uvec4 mode;
} draw;

vec4 diffuse, specular, texel;

vec4 argument(uint a) {
    vec4 v;
    uint s = a & 15u;
    if (s == 0u || s == 1u) v = diffuse;
    else if (s == 2u) v = texel;
    else if (s == 3u) v = draw.factor;
    else v = specular;
    if ((a & 16u) != 0u) v = 1.0 - v;
    if ((a & 32u) != 0u) v = vec4(v.a);
    return v;
}

float alphaOperation(uint word) {
    uint op = word & 255u;
    float a = argument((word >> 8) & 255u).a;
    float b = argument((word >> 16) & 255u).a;
    if (op == 1u) return diffuse.a;
    if (op == 2u) return a;
    if (op == 3u) return b;
    if (op == 4u) return a * b;
    if (op == 5u) return min(a * b * 2.0, 1.0);
    if (op == 6u) return min(a * b * 4.0, 1.0);
    if (op == 7u) return min(a + b, 1.0);
    if (op == 8u) return clamp(a + b - 0.5, 0.0, 1.0);
    if (op == 9u) return clamp((a + b - 0.5) * 2.0, 0.0, 1.0);
    if (op == 10u) return clamp(a - b, 0.0, 1.0);
    if (op == 11u) return min(a + b - a * b, 1.0);
    if (op == 12u) return mix(b, a, diffuse.a);
    if (op == 13u) return mix(b, a, texel.a);
    return mix(b, a, draw.factor.a);
}

void main() {
    radialVisibility(radialEye, ivec2(gl_FragCoord.xy), draw.mode.x);
    uint flags = draw.mode.x;
    if (kOwnerValue > 0.0 && (flags & 32u) != 0u) {
        diffuse = (flags & 1u) != 0u ? colorFlat : colorSmooth;
        specular = (flags & 1u) != 0u ? specularFlat : specularSmooth;
        vec2 uv = (flags & 2u) != 0u ? uvPerspective : uvAffine;
        texel = (flags & 4u) != 0u ? texture(image, uv) : vec4(1.0);
        float alpha = (flags & 128u) != 0u
            ? ((flags & 512u) != 0u ? texel.a : diffuse.a)
            : alphaOperation(draw.mode.z);
        uint f = draw.mode.w & 255u;
        float r = float((draw.mode.w >> 8) & 255u) / 255.0;
        bool pass = f == 8u || (f == 2u && alpha < r) || (f == 3u && alpha == r) ||
                    (f == 4u && alpha <= r) || (f == 5u && alpha > r) ||
                    (f == 6u && alpha != r) || (f == 7u && alpha >= r);
        if (!pass) discard;
    }
    outOwner = kOwnerValue;
#ifdef MW34_TEMPORAL_OBJECT
    outPrevPos = vec4(prevWorldPos, temporalObjectId >= 2u ? float(temporalObjectId) : 1.0);
#else
    outPrevPos = vec4(0.0);
#endif
}
