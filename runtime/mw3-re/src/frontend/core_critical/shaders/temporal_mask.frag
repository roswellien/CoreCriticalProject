#version 450
#extension GL_GOOGLE_include_directive : require
// Depth-tested ownership pass (FidelityFX P2b, #107) and, with kReactiveMode
// set, the reactive pass that measures blended draws' coverage (P3b, #1199).
// Shares vertex shaders, layouts, and push constants with the main world pass
// so depth comparison, jittered viewport, scissor, radial range discard, and
// alpha-test discard match known static draws. Unknown alpha/displacement
// paths conservatively invalidate their whole projected triangle footprint.
#include "radial_visibility.glsl"
layout(constant_id = 0) const float kOwnerValue = 0.0;
// How the reactive pass measures a draw; TemporalReactiveMode in temporal_stage.inc.
layout(constant_id = 1) const uint kReactiveMode = 0u;
const uint kReactiveAlpha = 1u;
const uint kReactiveLight = 2u;
const uint kReactiveMultiply = 3u;
const uint kReactiveProcedural = 4u;
// 0.9, rounded to a whole R8 step so that every driver stores the same byte.
const float kMaxReactive = 230.0 / 255.0;
// Owners above this are trusted; 32/255 only says that an untrusted surface
// belongs to the zoom view.
const float kTrustedOwner = 48.0 / 255.0;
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

vec4 operation(uint word) {
    uint op = word & 255u;
    vec4 a = argument((word >> 8) & 255u);
    vec4 b = argument((word >> 16) & 255u);
    if (op == 1u) return diffuse;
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

vec2 drawUv(uint flags) {
    return (flags & 2u) != 0u ? uvPerspective : uvAffine;
}

// A flat patch of ground hit by rain: u 6 to 8, as in d3d_scene.frag. The colour
// shader draws only a few small impacts on it, often none, so its vertex alpha says
// nothing about what is visible. Procedural draws are never models, so bit 256 is
// the rain flag here.
bool rainGroundPatch(uint flags) {
    float u = drawUv(flags).x;
    return (flags & 256u) != 0u && u >= 6.0 && u < 8.0;
}

// The draw's colour before blending. Soft edges and range fading are left out:
// they only weaken an effect. Fog is left out because it changes colour, not alpha.
// It could add light to an additive or multiplying draw, but the game turns fog off
// for those.
vec4 shadedColour(uint flags) {
    diffuse = (flags & 1u) != 0u ? colorFlat : colorSmooth;
    specular = (flags & 1u) != 0u ? specularFlat : specularSmooth;
    vec2 uv = drawUv(flags);
    texel = (flags & 4u) != 0u ? texture(image, uv) : vec4(1.0);
    bool tinted = (flags & 128u) != 0u;
    if (!tinted) return vec4(operation(draw.mode.y).rgb, operation(draw.mode.z).a);
    // Damage tint: mode.y packs the tint colour and mode.z holds its weight.
    vec3 tint = vec3(draw.mode.y & 255u, (draw.mode.y >> 8) & 255u,
                     (draw.mode.y >> 16) & 255u) / 255.0;
    vec3 rgb = mix(diffuse.rgb * texel.rgb, tint, uintBitsToFloat(draw.mode.z));
    return vec4(rgb, (flags & 512u) != 0u ? texel.a : diffuse.a);
}

float reactiveCoverage(vec4 colour, uint flags) {
    float coverage = colour.a;
    if (kReactiveMode == kReactiveLight)
        coverage = max(colour.r, max(colour.g, colour.b));
    else if (kReactiveMode == kReactiveMultiply)
        coverage = 1.0 - min(colour.r, min(colour.g, colour.b));
    else if (kReactiveMode == kReactiveProcedural)
        coverage = rainGroundPatch(flags) ? 0.0 : diffuse.a;
    return clamp(coverage, 0.0, kMaxReactive);
}

void main() {
    radialVisibility(radialEye, ivec2(gl_FragCoord.xy), draw.mode.x);
    uint flags = draw.mode.x;
    bool reactive = kReactiveMode != 0u;
    bool alphaTested = (flags & 32u) != 0u && (reactive || kOwnerValue > kTrustedOwner);
    vec4 colour = vec4(0.0);
    if (reactive || alphaTested) colour = shadedColour(flags);
    if (alphaTested) {
        float alpha = colour.a;
        uint f = draw.mode.w & 255u;
        float r = float((draw.mode.w >> 8) & 255u) / 255.0;
        bool pass = f == 8u || (f == 2u && alpha < r) || (f == 3u && alpha == r) ||
                    (f == 4u && alpha <= r) || (f == 5u && alpha > r) ||
                    (f == 6u && alpha != r) || (f == 7u && alpha >= r);
        if (!pass) discard;
    }
    outOwner = reactive ? reactiveCoverage(colour, flags) : kOwnerValue;
#ifdef MW34_TEMPORAL_OBJECT
    outPrevPos = vec4(prevWorldPos, float(temporalObjectId));
#else
    outPrevPos = vec4(0.0);
#endif
}
