#version 450
#extension GL_GOOGLE_include_directive : require
// Direct3D 6 fixed-function pixel stage for one texture stage: colour/alpha operation and arguments,
// flat or Gouraud colour, perspective or affine texture coordinates, specular add, vertex fog (specular
// alpha) and alpha test. Unmodelled states are refused on the host before a draw reaches this shader.
#include "radial_visibility.glsl"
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
#ifdef MW34_SOFT_EDGES
    // Soft sprite edges (#892, soft_sprite_edges.hpp): an effect sprite fades
    // over the last few metres before the surface behind it instead of
    // cutting off. Depth is near / distance (reversed). Scene depth 0 behind
    // the sprite is the cleared sky: nothing to meet.
    if ((flags & 1024u) != 0u && draw.softEdge.x > 0.0 && draw.softEdge.y > 0.0 &&
        gl_FragCoord.z > 0.0) {
        float sceneDepth = texelFetch(softEdgeDepth, ivec2(gl_FragCoord.xy), 0).r;
        if (sceneDepth > 0.0) {
            float spriteDistance = draw.softEdge.x / gl_FragCoord.z;
            float sceneDistance = draw.softEdge.x / sceneDepth;
            float remaining = clamp((sceneDistance - spriteDistance) / draw.softEdge.y, 0.0, 1.0);
            // Added light fades through its colour; blended sprites through alpha.
            if ((flags & 2048u) != 0u) rgb *= remaining;
            else alpha *= remaining;
        }
    }
    // Fire and explosion artwork at reduced brightness (kFireballBrightness).
    if ((flags & 4096u) != 0u) rgb *= draw.softEdge.z;
#endif
    // Missile exhaust (#895, renderer/missile_exhaust.hpp kExhaustFlag): an
    // untextured flame polygon whose UVs say where it is. v runs 0 at the
    // nozzle to 1 at the tail; u 0..1 across a ribbon, 2..3 across the glow.
    // It adds light (ONE, ONE), so its colour is its brightness.
    if ((flags & 8192u) != 0u) {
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
    result = vec4(rgb, alpha);
}

void main() {
    vec4 visibility = radialVisibility(radialEye, ivec2(gl_FragCoord.xy), draw.mode.x);
    shadeScene();
    result.rgb = mix(visibility.rgb, result.rgb, visibility.a);
}
