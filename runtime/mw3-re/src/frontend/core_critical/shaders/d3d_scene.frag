#version 450
#extension GL_GOOGLE_include_directive : require
// Direct3D 6 fixed-function pixel stage for one texture stage: colour/alpha operation and arguments,
// flat or Gouraud colour, perspective or affine texture coordinates, specular add, vertex fog (specular
// alpha) and alpha test. Unmodelled states are refused on the host before a draw reaches this shader.
#include "radial_visibility.glsl"
#include "soft_sprite_edges.glsl"
layout(location=11) in vec4 radialEye;
layout(location=0) in vec2 uvPerspective;
layout(location=1) noperspective in vec2 uvAffine;
layout(location=2) in vec4 colorSmooth;
layout(location=3) flat in vec4 colorFlat;
layout(location=4) in vec4 specularSmooth;
layout(location=5) flat in vec4 specularFlat;
layout(location=10) in vec4 fogFactors;
layout(set=0,binding=0) uniform sampler2D image;
layout(location=0) out vec4 result;
// mode.x flags: 1 flat, 2 perspective, 4 textured, 8 specular, 16 fog, 32 alpha test,
// 64 premultiplied sharp 2D sampling (the native HUD/canvas), 128 damage tint,
// 512 selects the textured alpha source for tinted model draws.
// Normally mode.y/z hold colour/alpha operations. With tint, mode.y packs RGB8
// and mode.z stores the float weight; bit 512 retains textured alpha selection.
// mode.w alpha function | reference << 8.
#ifdef MW34_SOFT_EDGES
// softEdge: x the camera's near plane in world units, y the fade distance,
// z the fireball brightness (#892).
layout(push_constant) uniform Push {
    vec4 target; vec4 fogColor; vec4 factor; uvec4 mode; vec4 radialProjection; vec4 softEdge;
} draw;
// The scene depth copied before effect sprites, at the render size.
layout(set=1,binding=0) uniform sampler2D softEdgeDepth;
#else
layout(push_constant) uniform Push { vec4 target; vec4 fogColor; vec4 factor; uvec4 mode; } draw;
#endif
vec4 diffuse, specular, texel;
// Value noise for the modern blast's particles (#939): smooth, repeatable
// patterns from a position, so each puff has its own billowing shape.
float blastHash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float blastNoise(vec2 p) {
    vec2 cell = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = blastHash(cell), b = blastHash(cell + vec2(1.0, 0.0));
    float c = blastHash(cell + vec2(0.0, 1.0)), d = blastHash(cell + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}
float blastFbm(vec2 p) {
    float sum = 0.0, weight = 0.5;
    for (int octave = 0; octave < 4; ++octave) {
        sum += weight * blastNoise(p);
        p = p * 2.03 + 17.0;
        weight *= 0.5;
    }
    return sum;
}
vec4 argument(uint a) {
    vec4 v;
    uint s = a & 15u;
    if (s == 0u || s == 1u) v = diffuse;      // D3DTA_DIFFUSE, D3DTA_CURRENT (stage 0: diffuse)
    else if (s == 2u) v = texel;              // D3DTA_TEXTURE
    else if (s == 3u) v = draw.factor;        // D3DTA_TFACTOR
    else v = specular;                        // D3DTA_SPECULAR
    if ((a & 16u) != 0u) v = 1.0 - v;         // D3DTA_COMPLEMENT
    if ((a & 32u) != 0u) v = vec4(v.a);       // D3DTA_ALPHAREPLICATE
    return v;
}
vec4 operation(uint word) {
    uint op = word & 255u;
    vec4 a = argument((word >> 8) & 255u), b = argument((word >> 16) & 255u);
    if (op == 1u) return diffuse;                         // DISABLE: current passes through
    if (op == 2u) return a;                               // SELECTARG1
    if (op == 3u) return b;                               // SELECTARG2
    if (op == 4u) return a * b;                           // MODULATE
    if (op == 5u) return min(a * b * 2.0, 1.0);           // MODULATE2X
    if (op == 6u) return min(a * b * 4.0, 1.0);           // MODULATE4X
    if (op == 7u) return min(a + b, 1.0);                 // ADD
    if (op == 8u) return clamp(a + b - 0.5, 0.0, 1.0);    // ADDSIGNED
    if (op == 9u) return clamp((a + b - 0.5) * 2.0, 0.0, 1.0); // ADDSIGNED2X
    if (op == 10u) return clamp(a - b, 0.0, 1.0);         // SUBTRACT
    if (op == 11u) return min(a + b - a * b, 1.0);        // ADDSMOOTH
    if (op == 12u) return mix(b, a, diffuse.a);           // BLENDDIFFUSEALPHA
    if (op == 13u) return mix(b, a, texel.a);             // BLENDTEXTUREALPHA
    return mix(b, a, draw.factor.a);                      // BLENDFACTORALPHA (14)
}
void shadeScene() {
    uint flags = draw.mode.x;
    diffuse = (flags & 1u) != 0u ? colorFlat : colorSmooth;
    specular = (flags & 1u) != 0u ? specularFlat : specularSmooth;
    if (fogFactors.w > 1.5) {
        specular.a = clamp(fogFactors.x, 0.0, 1.0);
    } else if (fogFactors.w > 0.5) {
        // Native geometry shares this unlit fragment path. Clamp before any consumer.
        vec3 amounts = clamp(fogFactors.xyz, 0.0, 1.0);
        specular.a = (1.0 - amounts.x * amounts.y) * (1.0 - amounts.z);
    }
    vec2 uv = (flags & 2u) != 0u ? uvPerspective : uvAffine;
    if ((flags & 64u) != 0u) {
        // Match SDL's sharp layer sampling at the quad's actual output density.
        // Filtering and unpremultiplication stay on the GPU, even at 4K.
        vec2 size = vec2(textureSize(image, 0));
        vec2 scale = max(vec2(1.0), 1.0 / max(fwidth(uv) * size, vec2(0.000001)));
        vec2 position = uv * size;
        vec2 base = floor(position), delta = position - base - 0.5;
        vec2 radius = 0.5 - 0.5 / scale;
        texel = texture(image, (base + (delta - clamp(delta, -radius, radius)) * scale + 0.5) / size);
        if (texel.a > 0.0) texel.rgb /= texel.a;
    } else {
        texel = (flags & 4u) != 0u ? texture(image, uv) : vec4(1.0);
    }
    bool tinted = (flags & 128u) != 0u;
    vec3 rgb = operation(tinted ? (4u | (2u << 8)) : draw.mode.y).rgb;
    float alpha = operation(tinted ? ((flags & 512u) != 0u ? (2u | (2u << 8)) : 2u)
                                   : draw.mode.z).a;
    if (tinted) {
        vec3 tint = vec3(draw.mode.y & 255u, (draw.mode.y >> 8) & 255u,
                         (draw.mode.y >> 16) & 255u) / 255.0;
        rgb = mix(rgb, tint, uintBitsToFloat(draw.mode.z));
    }
    if ((flags & 8u) != 0u) rgb = min(rgb + specular.rgb, 1.0);
    if ((flags & 16u) != 0u) rgb = mix(draw.fogColor.rgb, rgb, specular.a);
    if ((flags & 32u) != 0u) {
        uint f = draw.mode.w & 255u;
        float r = float((draw.mode.w >> 8) & 255u) / 255.0;
        bool pass = f == 8u || (f == 2u && alpha < r) || (f == 3u && alpha == r) || (f == 4u && alpha <= r) ||
                    (f == 5u && alpha > r) || (f == 6u && alpha != r) || (f == 7u && alpha >= r);
        if (!pass) discard;
    }
    // Missile exhaust (#895, renderer/missile_exhaust.hpp kExhaustFlag): an
    // untextured flame polygon whose UVs say where it is. v runs 0 at the
    // nozzle to 1 at the tail; u 0..1 across a ribbon, 2..3 across the glow.
    // It adds light (ONE, ONE), so its colour is its brightness.
    bool blastSmoke = false;
    if ((flags & 8192u) != 0u && uv.x >= 4.0) {
        // The modern blast's particles (#939, mech3/blast.cpp): u = kind base
        // (4 fire, 6 smoke, 8 spark) + 0..1 across, v = seed * 2 + 0..1. The
        // vertex colour is the particle's colour (alpha its opacity) and the
        // specular red its age, 0..1, which the noise drifts with.
        float base = floor(uv.x * 0.5) * 2.0;
        float seed = floor(uv.y * 0.5);
        vec2 local = vec2(uv.x - base, uv.y - seed * 2.0);
        float age = specular.r;
        vec2 fromCentre = (local - 0.5) * 2.0;
        float r = length(fromCentre);
        vec2 noiseAt = local * 3.5 + vec2(seed * 7.13, seed * 3.71) + vec2(age * 1.7, -age * 2.3);
        if (base < 5.0) {
            // Fire: a ragged round puff, hotter towards its middle. Added light.
            float n = blastFbm(noiseAt);
            float shape = clamp((1.0 - r - (n - 0.5) * 0.9) * 2.5, 0.0, 1.0);
            float core = clamp(1.0 - r * 1.3, 0.0, 1.0);
            rgb = diffuse.rgb * shape * (0.55 + 0.9 * n) * (0.7 + 0.6 * core);
            alpha = 1.0;
        } else if (base < 7.0) {
            // Smoke and dust: a soft, lumpy puff, blended by its opacity. As
            // it ages the noise eats into it, more and more, and is stretched
            // upward, so an old puff is broken wisps rather than a ball.
            vec2 wispAt = vec2(noiseAt.x * 0.8, noiseAt.y * mix(0.8, 0.45, age));
            float n = blastFbm(wispAt);
            float erosion = age * 0.75;
            float shape = clamp((1.0 - r - (n - 0.5) * mix(1.1, 1.8, age) - erosion) * 2.0, 0.0, 1.0);
            float wisps = mix(1.0, smoothstep(0.35, 0.75, n), age);
            rgb = diffuse.rgb * (0.75 + 0.5 * n);
            alpha = diffuse.a * shape * wisps;
            blastSmoke = true;
        } else {
            // A spark: bright along its middle line, fading towards its tail.
            float across = abs(local.x * 2.0 - 1.0);
            float shape = exp(-across * across * 6.0) * (1.0 - local.y * 0.8);
            rgb = diffuse.rgb * shape;
            alpha = 1.0;
        }
    } else if ((flags & 8192u) != 0u) {
        if (uv.x >= 2.0) {
            vec2 d = (vec2(uv.x - 2.0, uv.y) - 0.5) * 2.0;
            float r2 = dot(d, d);
            float glow = exp(-r2 * 5.0) * clamp((1.0 - r2) * 4.0, 0.0, 1.0);
            vec3 colour = mix(vec3(1.0, 0.45, 0.12), vec3(1.0, 0.95, 0.80), clamp(1.0 - r2 * 2.5, 0.0, 1.0));
            rgb = colour * glow * 0.9;
        } else {
            float along = clamp(uv.y, 0.0, 1.0);
            float across = abs(uv.x * 2.0 - 1.0);
            float start = min(along * 25.0, 1.0);  // no hard edge at the nozzle
            float width = mix(0.55, 0.06, along);  // tapers to the tail
            float d = across / width;
            float plume = exp(-d * d * 3.0) * pow(1.0 - along, 1.2) * start;
            float core = exp(-d * d * 14.0) * pow(1.0 - along, 3.0) * start;
            rgb = vec3(1.0, 0.42, 0.10) * plume * 0.85 + vec3(1.0, 0.93, 0.75) * core;
        }
        alpha = 1.0;
    }
#ifdef MW34_SOFT_EDGES
    // After the procedural effects, so the blast's particles fade at surfaces too.
    applySoftSpriteEdge(flags, draw.softEdge, softEdgeDepth, rgb, alpha);
#endif
    // Blast smoke is drawn multiplying what is behind it (ZERO, SRCCOLOR), so
    // its coverage becomes how far the colour pulls the scene towards it:
    // 1 where there is no smoke, the smoke's colour where it is solid.
    if (blastSmoke) {
        rgb = mix(vec3(1.0), rgb, clamp(alpha, 0.0, 1.0));
        alpha = 1.0;
    }
    result = vec4(rgb, alpha);
}

void main() {
    vec4 visibility = radialVisibility(radialEye, ivec2(gl_FragCoord.xy), draw.mode.x);
    shadeScene();
    result.rgb = mix(visibility.rgb, result.rgb, visibility.a);
}
