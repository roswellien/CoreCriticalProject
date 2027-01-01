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
// 512 selects the textured alpha source for tinted model draws, 256 cockpit alpha or rain tag.
// Normally mode.y/z hold colour/alpha operations. With tint, mode.y packs RGB8
// and mode.z stores the float weight; bit 512 retains textured alpha selection.
// mode.w alpha function | reference << 8.
#ifdef MW34_SOFT_EDGES
// softEdge: x the camera's near plane in world units, y the fade distance,
// z the fireball brightness (#892).
layout(push_constant) uniform Push {
    vec4 target; vec4 fogColor; vec4 factor; uvec4 mode; vec4 radialProjection; vec4 softEdge;
    // The wet screen pass only (#997): rows 1 and 2 of the world-to-view
    // rotation, the eye's y and z in w (row 0 and the eye's x are in factor;
    // softEdge y, z, w are the wetness, puddles and clock).
    vec4 wetCamera1; vec4 wetCamera2;
} draw;
// The scene depth copied before effect sprites, at the render size.
layout(set=1,binding=0) uniform sampler2D softEdgeDepth;
// The scene colour copied before the world rain's cockpit glass and wet
// screen pass (#997); for the effects reflection pass (#1074), sceneColor
// holds the current displayed scene and effectsColor holds the isolated
// emission/depth source mask (RGB premultiplied emission, A zero for Light
// or log-encoded view-space depth for Fire).
layout(set=1,binding=1) uniform sampler2D sceneColor;
layout(set=1,binding=2) uniform sampler2D effectsColor;
#define WET_FRAME_SET 1
#define WET_FRAME_ACCESS readonly
#include "wet_frame.glsl"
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
#ifdef MW34_SOFT_EDGES
// ---------------------------------------------------------------------------
// The world rain's wet screen pass (#997, mech3/world_rain.h kWetScreenU).
// One polygon over the screen, drawn after the opaque world over copies of
// its colour (sceneColor) and depth (softEdgeDepth). For each pixel it
// rebuilds the point seen there in view space and in the world, then:
// - on flat ground and in low spots, as the puddles fill, lays still water
//   that mirrors the scene and the sky, stirred by the rings of falling drops,
//   with a darker damp edge blending it into the ground;
// - on every other wet surface, adds a faint, blurred reflection of whatever
//   the scene shows there (the surface shader already adds the sky's).
// Reflections are traced through the depth copy (screen-space reflection);
// where a ray leaves the screen the sky pixel it reached, or the rain colour,
// stands in.
float wetHash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float wetNoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(wetHash(i), wetHash(i + vec2(1, 0)), f.x), mix(wetHash(i + vec2(0, 1)), wetHash(i + vec2(1, 1)), f.x), f.y);
}
// Gradient noise (0..1) for the puddles' outlines: value noise cut at a
// level gives straight-sided blobs along its grid; this gives round ones.
// A hash without sin(), which loses precision on large world coordinates.
float wetCellHash(vec2 cell) {
    vec3 p3 = fract(vec3(cell.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}
vec2 wetGradient(vec2 cell) {
    float angle = wetCellHash(cell) * 6.2831853;
    return vec2(cos(angle), sin(angle));
}
float wetSmoothNoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float a = dot(wetGradient(i), f);
    float b = dot(wetGradient(i + vec2(1, 0)), f - vec2(1, 0));
    float c = dot(wetGradient(i + vec2(0, 1)), f - vec2(0, 1));
    float d = dot(wetGradient(i + vec2(1, 1)), f - vec2(1, 1));
    return 0.5 + 0.7 * mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}
// The view ray (x / z, y / z) of a render pixel and back: the pass's UVs are
// a straight-line map of the screen, so two numbers per axis describe it.
vec2 wetRayScale, wetRayOrigin;
vec2 wetRayAt(vec2 pixel) { return wetRayOrigin + pixel * wetRayScale; }
vec2 wetPixelOf(vec2 ray) { return (ray - wetRayOrigin) / wetRayScale; }
// View-space distance along z of the scene at a pixel; 0 for the sky (no
// depth, or the sky dome beyond the draw distance, fogColor.x).
float wetSceneZ(vec2 pixel) {
    ivec2 limit = textureSize(softEdgeDepth, 0) - 1;
    float depth = texelFetch(softEdgeDepth, clamp(ivec2(pixel), ivec2(0), limit), 0).r;
    float z = depth > 0.0 ? draw.softEdge.x / depth : 0.0;
    return z < draw.fogColor.x ? z : 0.0;
}
vec3 wetViewPoint(vec2 pixel, float z) { return vec3(wetRayAt(pixel) * z, z); }
vec3 wetToWorld(vec3 v) {
    return vec3(dot(v, draw.factor.xyz), dot(v, draw.wetCamera1.xyz), dot(v, draw.wetCamera2.xyz));
}
vec3 wetEye() { return vec3(draw.factor.w, draw.wetCamera1.w, draw.wetCamera2.w); }
// The world's up in view space is the rotation's row 1.
vec3 wetUpView() { return draw.wetCamera1.xyz; }
// Rings spreading from drops landing on still water: the slope they give
// (world x and z) at a point, for this clock.
vec2 wetRipples(vec2 p, float time, float rain) {
    vec2 slope = vec2(0.0);
    const float cell = 0.55;
    vec2 base = floor(p / cell);
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            vec2 id = base + vec2(x, y);
            float seed = wetHash(id);
            // Each cell takes a drop every 0.6 to 1.4 seconds; light rain skips some.
            float period = 0.6 + 0.8 * wetHash(id + 17.0);
            float life = time / period + seed * 13.0;
            float phase = fract(life);
            float drop = floor(life);
            if (wetHash(id + drop * 0.37) > 0.25 + 0.75 * rain) continue;
            vec2 centre = (id + vec2(wetHash(id + drop), wetHash(id + drop + 5.0))) * cell;
            vec2 d = p - centre;
            float dist = length(d);
            float radius = phase * 0.32;
            float ring = (dist - radius) / 0.025;
            float wave = -ring * exp(-ring * ring) * (1.0 - phase) * (1.0 - phase);
            if (dist > 1e-4) slope += d / dist * wave;
        }
    return slope * 0.35;
}
// The effects reflection pass (u 200 and up) reads the isolated source mask
// captured in effectsColor (#1074): RGB holds premultiplied emission from
// eligible combat lights and fires (never rain or smoke), and A is 0 for
// Light sources (full reach) or a positive log-encoded view-space Z for Fire
// sources (faded by 3D distance to the puddle and rejected when off the
// reflected ray). texelFetch avoids linear filtering mixing Light/empty alpha
// with Fire depth.
bool wetEffects = false;
// How far the outline level falls as the puddles fill. More lets the pools join
// up: 0.22 put water over about 17% of flat ground and a third of low ground,
// which read as a lake. 0.195 keeps full puddles near 12% and 24%; at 0.17 they
// all but vanished from gentle hills.
const float kPuddleSpread = 0.195;
// The share of the mirror a puddle shows; the darkened ground shows through the rest.
const float kPuddleMirrorShare = 0.5;
// How much of a puddle's colour is reflection. Still water reads as a mirror at
// the low angles a pilot sees it from (a raw Fresnel term alone would leave the
// near puddles a faint stain).
float wetPuddleReflection(float fresnel, float depthIn) {
    return kPuddleMirrorShare * mix(0.6, 1.0, fresnel) * mix(0.75, 0.97, depthIn);
}
vec3 wetReceiverP = vec3(0.0);
vec3 wetReceiverR = vec3(0.0, 0.0, 1.0);
const float kFireDepthMin = 1.0;
const float kFireDepthMax = 4096.0;
const float kFireAlphaMin = 1.0 / 255.0;
const float kFireFadeNear = 28.0;
const float kFireFadeFar = 80.0;
float encodeFireDepth(float z) {
    float t = clamp(log2(clamp(z, kFireDepthMin, kFireDepthMax)) / log2(kFireDepthMax), 0.0, 1.0);
    return mix(kFireAlphaMin, 1.0, t);
}
float decodeFireDepth(float encoded) {
    float t = clamp((encoded - kFireAlphaMin) / (1.0 - kFireAlphaMin), 0.0, 1.0);
    return exp2(t * log2(kFireDepthMax));
}
vec3 wetSampleEffects(vec2 at, bool allowFire) {
    ivec2 size = textureSize(effectsColor, 0);
    ivec2 coord = clamp(ivec2(at * vec2(size)), ivec2(0), size - 1);
    vec4 mask = texelFetch(effectsColor, coord, 0);
    if (max(mask.r, max(mask.g, mask.b)) <= 0.0) return vec3(0.0);
    if (mask.a < 0.5 / 255.0) return mask.rgb;
    if (!allowFire) return vec3(0.0);
    float fireZ = decodeFireDepth(mask.a);
    vec3 sourcePos = wetViewPoint(vec2(coord) + 0.5, fireZ);
    vec3 toSource = sourcePos - wetReceiverP;
    float dist = length(toSource);
    float distanceFade = 1.0 - smoothstep(kFireFadeNear, kFireFadeFar, dist);
    if (distanceFade <= 0.0) return vec3(0.0);
    float proj = dot(toSource, wetReceiverR);
    if (proj <= 0.0) return vec3(0.0);
    float perpDist = length(toSource - wetReceiverR * proj);
    float tolerance = max(3.0, 0.25 * proj);
    float rayMatch = 1.0 - smoothstep(tolerance * 0.5, tolerance, perpDist);
    return mask.rgb * (distanceFade * rayMatch);
}
vec3 wetSample(vec2 at) {
    if (!wetEffects) return textureLod(sceneColor, at, 0.0).rgb;
    return wetSampleEffects(at, true);
}
vec3 wetSampleSky(vec2 at) {
    if (!wetEffects) return textureLod(sceneColor, at, 0.0).rgb;
    return wetSampleEffects(at, false);
}
// The sky's colour as the screen shows it, averaged once per frame
// (wet_prepare.comp), for a reflected ray that leaves the screen. The rain
// colour, dimmed, if no sky was in view.
vec3 wetSkyColour(vec3 fallback) {
    vec4 average = wetEffects ? wetFrame.effectsSky : wetFrame.sceneSky;
    return average.w > 0.0 ? average.rgb : fallback;
}
// Whether any effect light lies in this pixel's tile or the tiles beside it.
bool wetNearLight(vec2 pixel) {
    ivec2 size = textureSize(effectsColor, 0);
    ivec2 tile = ivec2(clamp(pixel, vec2(0.0), vec2(size - 1)) / float(wetTileSize(size)));
    return wetTileLit(tile);
}
// The reflection trace: where it starts and how each step grows.
const int kTraceSteps = 40;
const float kTraceStart = 0.4;
// No trace gets further than this: kTraceSteps steps of t * 1.18 + 0.25.
const float kTraceReach = 1400.0;
// Whether the reflected ray passes near any effect light on its way across the
// screen. It looks along the whole path the trace could take, one tile's width
// at a time, from the pixel itself: a hit in the trace's first step can lie
// anywhere between the pixel and that step. A marked tile reaches one tile beyond the light in it, further
// than the trace's blur (9 pixels) or the light search's width, so a path
// without a marked tile cannot find light.
bool wetPathNearLight(vec3 P, vec3 R, vec2 screen) {
    if (P.z < 1.0) return true;  // too near the eye to follow; let the trace decide
    float reach = R.z < 0.0 ? min(kTraceReach, (1.0 - P.z) / R.z) : kTraceReach;
    vec3 B = P + R * max(reach, kTraceStart);
    vec2 a = wetPixelOf(P.xy / P.z), b = wetPixelOf(B.xy / max(B.z, 1.0));
    vec2 path = b - a;
    float pathLength = length(path);
    float tileSize = float(wetTileSize(ivec2(screen)));
    // No path crosses more tiles than this before it leaves the screen.
    const float kMostTiles = float(2 * kWetTileGrid);
    int steps = int(ceil(min(pathLength / tileSize, kMostTiles)));
    vec2 stride = path / max(pathLength, 1e-3) * tileSize;
    for (int i = 0; i <= steps; ++i) {
        vec2 pixel = a + stride * float(i);
        if (wetNearLight(pixel)) return true;
        // The trace stops where the path leaves the screen.
        if (any(lessThan(pixel, vec2(0.0))) || any(greaterThanEqual(pixel, screen))) break;
    }
    return false;
}
vec4 wetScreen(vec2 uv, vec4 rainColour, vec2 rayScale) {
    vec2 here = gl_FragCoord.xy;
    // The straight-line map from pixels to view rays, from this draw's UVs
    // (taken before any pixel leaves the draw).
    wetRayScale = rayScale;
    wetEffects = uv.x >= 150.0;
    vec2 rayHere = vec2(uv.x - (wetEffects ? 200.0 : 100.0), uv.y);
    wetRayOrigin = rayHere - here * wetRayScale;
    if (abs(wetRayScale.x) < 1e-9 || abs(wetRayScale.y) < 1e-9) discard;
    float wetness = clamp(draw.softEdge.y, 0.0, 1.0);
    float puddles = clamp(draw.softEdge.z, 0.0, 1.0);
    float time = draw.softEdge.w;
    float rain = clamp(rainColour.a, 0.0, 1.0);
    float z = wetSceneZ(here);
    // The sky, and the cockpit's own inside and frame (under the canopy).
    if (z <= 0.0 || z < 4.0) discard;
    // Far puddles thin out rather than shimmer, and the sheen fades with them.
    // Past the end of the fade the pass adds nothing, so stop before the costly part.
    float fade = 1.0 - smoothstep(180.0, 320.0, z);
    if (fade <= 0.0) discard;
    vec3 P = wetViewPoint(here, z);
    // The surface's normal from the depth around it, taking the nearer side
    // in each direction so edges do not smear.
    float zx1 = wetSceneZ(here + vec2(1, 0));
    float zx0 = wetSceneZ(here - vec2(1, 0));
    float zy1 = wetSceneZ(here + vec2(0, 1));
    float zy0 = wetSceneZ(here - vec2(0, 1));
    if ((zx1 <= 0.0 && zx0 <= 0.0) || (zy1 <= 0.0 && zy0 <= 0.0)) discard;
    vec3 Px1 = wetViewPoint(here + vec2(1, 0), zx1);
    vec3 Px0 = wetViewPoint(here - vec2(1, 0), zx0);
    vec3 Py1 = wetViewPoint(here + vec2(0, 1), zy1);
    vec3 Py0 = wetViewPoint(here - vec2(0, 1), zy0);
    vec3 dx = zx1 > 0.0 && (zx0 <= 0.0 || abs(zx1 - z) < abs(zx0 - z)) ? Px1 - P : P - Px0;
    vec3 dy = zy1 > 0.0 && (zy0 <= 0.0 || abs(zy1 - z) < abs(zy0 - z)) ? Py1 - P : P - Py0;
    vec3 nRaw = cross(dy, dx);
    float nLen2 = dot(nRaw, nRaw);
    if (!(nLen2 > max(1e-20, 1e-12 * dot(dx, dx) * dot(dy, dy)))) discard;
    vec3 nView = nRaw * inversesqrt(nLen2);
    if (dot(nView, P) > 0.0) nView = -nView;
    vec3 nWorld = wetToWorld(nView);
    vec3 world = wetToWorld(P) + wetEye();
    vec3 scene = texelFetch(sceneColor, ivec2(here), 0).rgb;
    vec2 screen = vec2(textureSize(sceneColor, 0));
    // How far this pixel's footprint is, in metres: small detail fades out with it.
    float footprint = z * length(wetRayScale);

    // --- Puddles: still water on flat ground and in low spots.
    // Only gentle ground holds water; walls and steep faces hold none. The
    // terrain is faceted, so any finer use of the slope would draw the
    // puddles' edges along the triangles' edges: the outlines come from the
    // noise alone.
    float level_ground = smoothstep(0.70, 0.82, nWorld.y);
    float threshold = 0.80 - kPuddleSpread * puddles;
    float field = 0.0;
    float lowness = 0.0;
    // Nothing below matters where no puddle can form (level_ground and puddles
    // multiply both the water and its margin).
    bool canHoldWater = level_ground > 0.0 && puddles > 0.0;
    if (canHoldWater) {
        // Rounded, irregular shapes: the noise's own coordinates are bent by a
        // second noise so the outlines meander.
        vec2 local = world.xz;
        vec2 warp = vec2(wetSmoothNoise(local / 7.0 + 3.1), wetSmoothNoise(local / 7.0 + 8.7)) * 3.5;
        vec2 at = local + warp;
        field = wetSmoothNoise(at / 8.0) * 0.62 + wetSmoothNoise(at / 3.0) * 0.28 + wetSmoothNoise(at / 1.2) * 0.10;
        // A low spot: lower than the ground several metres around it. Only a
        // nudge: the terrain's facets meet in straight creases, and a strong pull
        // toward them would line the puddles up along the triangles.
        // The nudge is at most 0.05, so where the noise is further than that below
        // the margin's start it cannot bring water here: skip the depth reads.
        if (field + 0.051 > threshold - 0.07) {
            vec3 upV = wetUpView();
            vec3 refAxis = abs(upV.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
            vec3 sideV = normalize(cross(upV, refAxis));
            vec3 frontV = normalize(cross(sideV, upV));
            float around = 0.0, counted = 0.0;
            for (int k = 0; k < 4; ++k) {
                vec3 offset = (k == 0 ? sideV : k == 1 ? -sideV : k == 2 ? frontV : -frontV) * 6.0;
                vec3 Q = P + offset;
                if (Q.z < 1.0) continue;
                vec2 pixel = wetPixelOf(Q.xy / Q.z);
                if (any(lessThan(pixel, vec2(0.0))) || any(greaterThanEqual(pixel, screen))) continue;
                float qz = wetSceneZ(pixel);
                if (qz <= 0.0) continue;
                float height = dot(wetViewPoint(pixel, qz) - P, upV);
                if (abs(height) < 3.0) around += height, counted += 1.0;
            }
            if (counted > 0.0) lowness = clamp(around / counted / 0.8, -1.0, 1.0);
        }
    }
    float level = field + 0.05 * lowness;
    float edgeSoft = 0.035 + 0.5 * footprint / 9.0;
    float water = level_ground * smoothstep(threshold, threshold + edgeSoft, level) * step(0.001, puddles);
    // The damp margin around a puddle, darker than the wet ground.
    float margin = level_ground * smoothstep(threshold - 0.07, threshold, level) * (1.0 - water) * puddles;
    float depthIn = smoothstep(threshold, threshold + 0.12, level);
    water *= fade;
    margin *= fade;

    // --- The sheen everywhere else: faint, blurred, only where it shows the scene.
    float sheen = wetness * mix(0.35, 1.0, smoothstep(0.0, 0.85, nWorld.y)) * (1.0 - water) * fade;
    if (water < 0.002 && margin < 0.002 && sheen < 0.02) discard;

    // The reflecting normal: still water is level (stirred by ripples); the
    // sheen follows the surface.
    vec3 upV = wetUpView();
    vec3 nReflect = nView;
    if (water > 0.0) {
        // Drop rings are too fine to see far away; skip them once faded out.
        float ringFade = 1.0 - smoothstep(0.02, 0.08, footprint);
        vec2 slope = ringFade > 0.0 ? wetRipples(world.xz, time, rain) * ringFade : vec2(0.0);
        slope += vec2(wetNoise(world.xz * 3.0 + time * 0.3), wetNoise(world.xz * 3.0 - time * 0.3 + 9.0)) * 0.02 - 0.01;
        // World x and z in view space are rows 0 and 2 of the rotation.
        vec3 nWater = normalize(upV - draw.factor.xyz * slope.x - draw.wetCamera2.xyz * slope.y);
        vec3 nMix = mix(nView, nWater, water);
        float nMixLen2 = dot(nMix, nMix);
        nReflect = nMixLen2 > 1e-12 ? nMix * inversesqrt(nMixLen2) : (water >= 0.5 ? nWater : nView);
    }
    vec3 V = normalize(P);
    vec3 R = reflect(V, nReflect);
    float NoV = clamp(dot(nReflect, -V), 0.0, 1.0);
    float fresnel = 0.02 + 0.98 * pow(1.0 - NoV, 5.0);
    float sheenAmount = min(fresnel, 0.45) * sheen * 0.6;
    // The effects reflection drops anything dimmer than 0.002 (below). Without
    // water the sheen is all it adds, and the light it reflects is at most 1,
    // so a weaker sheen cannot show: do not trace for it.
    if (wetEffects && water <= 0.0 && sheenAmount < 0.0019) discard;
    wetReceiverP = P;
    wetReceiverR = R;
    float covered = 0.0;  // how much effect light already lies over this pixel
    if (wetEffects) {
        // Effects write no depth, so the path walk cannot tell an effect beyond
        // the puddle (which the water mirrors) from one in front of it (which
        // it cannot: the reflected ray heads away from the eye). A fire or
        // beam in front of a puddle covers the puddle itself on screen: a
        // fire on nearer ground rises from lower on the screen through it. So
        // where effect light already lies over this pixel, the water is seen
        // through an effect, and what the walk found is most likely that same
        // effect: the reflection fades out there, and a fire is no longer
        // mirrored inside its own flames.
        if (wetNearLight(here)) {
            ivec2 maskSize = textureSize(effectsColor, 0);
            const vec2 near4[5] = vec2[](vec2(0.0), vec2(3.0, 0.0), vec2(-3.0, 0.0), vec2(0.0, 3.0), vec2(0.0, -3.0));
            for (int k = 0; k < 5; ++k) {
                ivec2 coord = clamp(ivec2(here + near4[k] * screen.y / 1440.0), ivec2(0), maskSize - 1);
                vec3 over = texelFetch(effectsColor, coord, 0).rgb;
                covered = max(covered, max(over.r, max(over.g, over.b)));
            }
        }
        if (covered >= 0.2) discard;
        // Most frames have light in only a small part of the screen. Where the
        // ray passes none and the sky it would mirror holds none, there is
        // nothing to add: stop before the trace.
        bool lightInSky = false;
        if (water > 0.0) {
            lightInSky = wetFrame.effectsSky.w > 0.0 && any(greaterThan(wetFrame.effectsSky.rgb, vec3(0.0)));
            if (R.z > 0.05) lightInSky = lightInSky || wetNearLight(wetPixelOf(R.xy / R.z));
        }
        if (!lightInSky && !wetPathNearLight(P, R, screen)) discard;
    }
    // Trace the reflected ray through the depth copy.
    vec3 hitColour = vec3(0.0);
    float hit = 0.0;
    float t = kTraceStart;
    float previousT = 0.0;
    float traceEnd = kTraceStart;  // how far along the ray stays on screen and in front of the scene
    for (int step = 0; step < kTraceSteps; ++step) {
        vec3 Q = P + R * t;
        if (Q.z < 1.0) break;
        vec2 pixel = wetPixelOf(Q.xy / Q.z);
        if (any(lessThan(pixel, vec2(0.0))) || any(greaterThanEqual(pixel, screen))) break;
        traceEnd = t;
        float sceneZ = wetSceneZ(pixel);
        if (sceneZ > 0.0 && Q.z > sceneZ && Q.z - sceneZ < max(1.0, 0.25 * t) && sceneZ > 4.0) {
            // Narrow the crossing down.
            float lo = previousT, hi = t;
            for (int k = 0; k < 5; ++k) {
                float mid = 0.5 * (lo + hi);
                vec3 M = P + R * mid;
                vec2 mp = wetPixelOf(M.xy / M.z);
                float mz = wetSceneZ(mp);
                if (mz > 0.0 && M.z > mz) hi = mid; else lo = mid;
            }
            traceEnd = hi;
            vec3 H = P + R * hi;
            vec2 hp = wetPixelOf(H.xy / H.z);
            // The sheen's reflection is blurred by distance; still water's is sharp.
            float blur = mix(0.5, clamp(hi * 0.6 / max(footprint, 1e-3) * 0.02, 1.0, 12.0), 1.0 - water);
            hitColour = wetSample(hp / screen);
            const vec2 taps[4] = vec2[](vec2(0.7, 0.3), vec2(-0.3, 0.7), vec2(-0.7, -0.3), vec2(0.3, -0.7));
            for (int k = 0; k < 4; ++k) hitColour += wetSample((hp + taps[k] * blur) / screen);
            hitColour /= 5.0;
            vec2 edge = min(hp, screen - hp) / screen;
            hit = smoothstep(0.0, 0.06, min(edge.x, edge.y));
            break;
        }
        previousT = t;
        t = t * 1.18 + 0.25;
    }
    // Where nothing was hit: the sky the ray reached on screen, or the rain colour.
    // Past the traced range: whatever the screen shows in the reflected
    // direction (a point at infinity), the far hills or the sky. A reflection
    // off level water looks as far above the horizon as the eye looks below
    // it, so this is mostly the bright sky and land near the horizon, not the
    // dark clouds overhead. Off the top of the screen: the top edge there.
    vec3 skyColour = vec3(0.0);
    // Only water shows it, and only where the ray did not fully hit the scene.
    if (water > 0.0 && hit < 1.0) {
        bool seenOnScreen = false;
        if (R.z > 0.05) {
            vec2 towards = clamp(wetPixelOf(R.xy / R.z), vec2(0.5), screen - 0.5);
            float towardsZ = wetSceneZ(towards);
            seenOnScreen = towardsZ <= 0.0 || towardsZ > 150.0;
            if (seenOnScreen) skyColour = wetSampleSky(towards / screen);
        }
        if (!seenOnScreen)
            skyColour = wetSkyColour(wetEffects ? vec3(0.0) : min(rainColour.rgb, vec3(1.0)) * 0.45);
    }
    if (wetEffects) {
        // Effects float in the air and write no depth, so the surface the ray
        // finally meets is behind them: a beam or a fireball is found along
        // the ray's path on screen instead. The path from the water to where
        // the ray meets the scene (or leaves the screen) is walked in even
        // screen steps, each widened across the path so a beam a few pixels
        // wide is not stepped over; the brightest light found is reflected.
        // Ripples bend the rays, so a beam shows as a streak in the water.
        vec3 along = vec3(0.0);
        if (water > 0.0) {
            vec3 A = P + R * kTraceStart, B = P + R * traceEnd;
            if (A.z >= 1.0 && B.z >= 1.0) {
                vec2 a = wetPixelOf(A.xy / A.z), b = wetPixelOf(B.xy / B.z);
                vec2 path = b - a;
                float pathLength = length(path);
                vec2 across = pathLength > 1e-3 ? vec2(-path.y, path.x) / pathLength : vec2(1.0, 0.0);
                float width = 1.5 * screen.y / 1440.0;
                const int kSteps = 48;
                for (int i = 0; i < kSteps; ++i) {
                    float f = (float(i) + 0.5) / float(kSteps);
                    vec2 pixel = mix(a, b, f);
                    // The ray's depth there: 1 / z runs straight across the screen.
                    float rayZ = 1.0 / mix(1.0 / A.z, 1.0 / B.z, f);
                    float sceneZ = wetSceneZ(pixel);
                    if (sceneZ > 0.0 && rayZ > sceneZ + max(1.0, 0.1 * rayZ)) break;  // behind the scene
                    if (!wetNearLight(pixel)) continue;
                    vec3 light = wetSample(pixel / screen);
                    light = max(light, wetSample((pixel + across * width) / screen));
                    light = max(light, wetSample((pixel - across * width) / screen));
                    light = max(light, wetSample((pixel + across * 2.5 * width) / screen) * 0.6);
                    light = max(light, wetSample((pixel - across * 2.5 * width) / screen) * 0.6);
                    along = max(along, light);
                }
            }
        }
        // Added on top (blended ONE, ONE): the wet pass's mirror and sheen
        // weights on the effects' light alone. Still water is a far better
        // mirror of a bright flash against the night than the weights alone
        // suggest (the flash is many times brighter than what it is shown
        // over), so the water's share is raised; the thin sheen's is not.
        const float kEffectsWaterGain = 2.5;
        vec3 added = vec3(0.0);
        if (water > 0.0) {
            float reflectAmount = wetPuddleReflection(fresnel, depthIn);
            vec3 mirror = max(along, mix(skyColour, hitColour, hit));
            added += mirror * reflectAmount * water * kEffectsWaterGain;
        }
        if (sheen > 0.0 && hit > 0.0)
            added += hitColour * sheenAmount * hit;
        added *= 1.0 - smoothstep(0.02, 0.2, covered);
        // A blast's light, raised for still water, can pass full white: added to
        // the puddle as it is, every channel would clip and the reflection
        // would turn a flat white. It is rolled off smoothly instead, keeping
        // its colour, and held to the room left above what the pixel already
        // shows (the copy taken just before this pass), so a bright fireball
        // stays orange in the water.
        float peak = max(added.r, max(added.g, added.b));
        if (peak < 0.002) discard;
        added *= (1.0 - exp(-peak)) / peak;
        vec3 shown = texelFetch(sceneColor, ivec2(here), 0).rgb;
        float room = max(1.0 - max(shown.r, max(shown.g, shown.b)), 0.0);
        float rolled = max(added.r, max(added.g, added.b));
        if (rolled > room) added *= room / rolled;
        if (max(added.r, max(added.g, added.b)) < 0.002) discard;
        return vec4(added, 1.0);
    }
    vec3 rgb = scene;
    // The damp margin.
    rgb *= 1.0 - 0.3 * margin;
    if (water > 0.0) {
        // Through shallow water the ground shows darker; deeper, the mirror wins.
        vec3 under = scene * mix(0.85, 0.65, depthIn);
        vec3 mirror = mix(skyColour, hitColour, hit);
        float reflectAmount = wetPuddleReflection(fresnel, depthIn);
        vec3 still = mix(under, mirror, reflectAmount);
        rgb = mix(rgb, still, water);
    }
    if (sheen > 0.0 && hit > 0.0) {
        float amount = sheenAmount * hit;
        rgb = mix(rgb, hitColour, amount);
    }
    return vec4(rgb, 1.0);
}
#endif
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
    // World rain (#997, renderer/world_rain.hpp kRainFlag): untextured, the
    // shape drawn from the UVs (mech3/world_rain.h). u 0..1 across a falling
    // streak (v 0 at the head, 1 at the tail); u 2..3 across a splash, v 0 at
    // its top to 1 at its foot, its impact point at v 0.75, its life phase in
    // the specular red; u 4..5 across a cluster of streaks, v as a streak's,
    // its layout seed in the specular green and its streaks' length in the
    // blue; u 6..7 and v cycle..cycle + 1 across a flat patch of ground being
    // hit, its impacts' clock in the specular red, its seed in the green and its
    // depth allowance in the blue; u 12..13 and v 0..1 across the whole
    // cockpit glass (untextured no longer: the water field is its texture).
    // Model draws use bit 256 for cockpit opacity. The TL shader also runs
    // without a depth copy, when the per-draw soft-edge flag is cleared.
#ifdef MW34_SOFT_EDGES
    bool rain = (flags & 256u) != 0u;
#else
    const bool rain = false;
#endif
    // Screen steps and footprints of rain UVs, taken once under uniform rain
    // control flow before any per-pixel uv.x branch or discard.
    vec2 rainStep = vec2(0.0);
    vec2 rainUvFwidth = vec2(0.0);
    if (rain) {
        vec2 duvX = dFdx(uv);
        vec2 duvY = dFdy(uv);
        rainStep = vec2(duvX.x, duvY.y);
        rainUvFwidth = abs(duvX) + abs(duvY);
    }
    if ((flags & 32u) != 0u) {
        uint f = draw.mode.w & 255u;
        float r = float((draw.mode.w >> 8) & 255u) / 255.0;
        bool pass = f == 8u || (f == 2u && alpha < r) || (f == 3u && alpha == r) || (f == 4u && alpha <= r) ||
                    (f == 5u && alpha > r) || (f == 6u && alpha != r) || (f == 7u && alpha >= r);
        if (!pass) discard;
    }
    bool rainSplash = rain && uv.x >= 2.0 && uv.x < 4.0;
    bool rainCluster = rain && uv.x >= 4.0 && uv.x < 6.0;
    bool rainPatch = rain && uv.x >= 6.0 && uv.x < 8.0;
    // u 8..9 across one segment of a lightning bolt (mech3/world_rain.h kBoltU).
    bool rainBolt = rain && uv.x >= 8.0 && uv.x < 10.0;
    bool glass = rain && uv.x >= 12.0 && uv.x < 50.0;
    if (rain && uv.x >= 50.0) {
#ifdef MW34_SOFT_EDGES
        if ((flags & 1024u) != 0u) {
            result = wetScreen(uv, diffuse, rainStep);
            return;
        }
#endif
        discard;
    }
    bool onGlass = glass;
    // Drops on the glass sit in front of everything; they are hidden where
    // the cockpit's own frame or panels (nearer than 2.5 m) are seen, so they
    // only cover the view out through the canopy.
    float throughGlass = 1.0;
#ifdef MW34_SOFT_EDGES
    if (onGlass && (flags & 1024u) != 0u && draw.softEdge.x > 0.0) {
        float sceneDepth = texelFetch(softEdgeDepth, ivec2(gl_FragCoord.xy), 0).r;
        if (sceneDepth > 0.0) throughGlass = smoothstep(2.0, 2.5, draw.softEdge.x / sceneDepth);
        // The cockpit covers much of the screen: no water is worked out behind it.
        if (throughGlass <= 0.0) discard;
    }
#endif
    if (glass) {
        // Water on the cockpit glass. The texture is the game's water field
        // (mech3/world_rain.cpp CanopyField::render): in a bead, R and G are
        // where the texel sits in it (63.5 per radius about 128) and A the
        // bead's radius (24 texels at 255); B is the thin film of mist and
        // trails. A bead is a small, nearly clear lens: it shows the scene
        // behind it shrunk and upside down, sharp, with a thin dark rim where
        // its edge turns the view away, and one tiny highlight. The film
        // only softens what is behind it.
        vec2 fieldUv = vec2(uv.x - 12.0, uv.y);
        // Filtered by hand: a bead's place is blended only between texels of
        // that one bead (the one nearest this point), never with the empty
        // glass beside it, whose 128, 128 would read as a bead's centre, nor
        // with a neighbouring bead where two touch.
        vec2 fieldSize = vec2(textureSize(image, 0));
        vec2 texelAt = fieldUv * fieldSize - 0.5;
        ivec2 base = ivec2(floor(texelAt));
        vec2 blend = texelAt - vec2(base);
        vec4 taps4[4];
        float weights[4];
        vec2 centres[4];
        int owner = -1;
        float filmValue = 0.0;
        for (int k = 0; k < 4; ++k) {
            ivec2 offset = ivec2(k & 1, k >> 1);
            taps4[k] = texelFetch(image, clamp(base + offset, ivec2(0), ivec2(fieldSize) - 1), 0);
            weights[k] = (offset.x == 1 ? blend.x : 1.0 - blend.x) * (offset.y == 1 ? blend.y : 1.0 - blend.y);
            filmValue += taps4[k].b * weights[k];
            vec2 at = (taps4[k].rg * 255.0 - 128.0) / 63.5;
            centres[k] = vec2(base + offset) - at * taps4[k].a * 24.0;  // that texel's bead centre
            if (taps4[k].a > 0.0 && (owner < 0 || dot(at, at) < dot((taps4[owner].rg * 255.0 - 128.0) / 63.5,
                                                               (taps4[owner].rg * 255.0 - 128.0) / 63.5)))
                owner = k;
        }
        vec2 place = vec2(0.0);
        float beadRadius = 0.0, beadWeight = 0.0;
        if (owner >= 0) {
            for (int k = 0; k < 4; ++k) {
                if (taps4[k].a <= 0.0 || distance(centres[k], centres[owner]) > 1.5) continue;
                place += (taps4[k].rg * 255.0 - 128.0) / 63.5 * weights[k];  // in radii from the centre
                beadRadius += taps4[k].a * 24.0 * weights[k];                // in field texels
                beadWeight += weights[k];
            }
        }
        float fromCentre = 9.0;
        if (beadWeight > 0.0) {
            place /= beadWeight, beadRadius /= beadWeight;
            fromCentre = length(place);
        }
        vec3 sky = min(diffuse.rgb, vec3(1.0));
        vec3 seen = sky * 0.5;  // with no scene copy: a faint film only
        float inBead = 0.0;
        float film = clamp(filmValue, 0.0, 1.0);
#ifdef MW34_SOFT_EDGES
        if ((flags & 1024u) != 0u) {
            vec2 screen = vec2(textureSize(sceneColor, 0));
            float radiusOnScreen = max(beadRadius * screen.x / fieldSize.x, 0.5);
            // The eye is focused on the battlefield, so the glass is out of
            // focus: every bead is softened by a few pixels (more on a larger
            // bead), its edge, rim and highlight as well as what it shows.
            float defocus = (1.5 + 0.08 * radiusOnScreen) * screen.y / 1440.0;  // pixels
            float soft = min(defocus / radiusOnScreen, 0.9);                      // in radii
            inBead = 1.0 - smoothstep(1.0 - soft, 1.0 + soft, fromCentre);
            film *= 1.0 - inBead;
            // Film this thin moves what is behind it by less than half a pixel at a
            // few percent: nobody can see it, but it covers much of the glass.
            const float kThinnestFilmSeen = 0.04;
            if (inBead < 0.003 && film * 0.55 < kThinnestFilmSeen) discard;
            vec2 here = gl_FragCoord.xy;
            const vec2 taps[6] = vec2[](vec2(0.8, 0.2), vec2(-0.7, 0.4), vec2(0.1, -0.9),
                                        vec2(-0.4, -0.6), vec2(0.5, 0.7), vec2(-0.9, -0.2));
            // The film: what is behind, a little blurred.
            vec3 behind = textureLod(sceneColor, here / screen, 0.0).rgb;
            float filmBlur = film * 3.0 * screen.y / 1440.0;
            for (int k = 0; k < 6; ++k) behind += textureLod(sceneColor, (here + taps[k] * filmBlur) / screen, 0.0).rgb;
            behind /= 7.0;
            seen = behind;
            // Most wet glass is film between the beads and needs no lens.
            if (inBead > 0.0) {
                // A bead is a low dome: through its middle the view is barely
                // moved (a little magnified); only toward the edge, where the
                // water curves down to the glass, is it bent hard.
                float r = min(fromCentre, 1.0);
                float bend = 0.25 + 2.6 * r * r * r;
                vec2 through = clamp(here - place * radiusOnScreen * bend, vec2(0.5), screen - 0.5);
                float lensBlur = defocus + radiusOnScreen * 0.04;
                vec3 lens = textureLod(sceneColor, through / screen, 0.0).rgb;
                for (int k = 0; k < 6; ++k) lens += textureLod(sceneColor, (through + taps[k] * lensBlur) / screen, 0.0).rgb;
                lens /= 7.0;
                // Barely any change in brightness inside; a faint, thin, soft rim.
                lens = mix(behind, lens, 0.85);
                float rim = smoothstep(0.88 - soft, 1.0, fromCentre) * (1.0 - smoothstep(1.0, 1.0 + soft, fromCentre));
                lens *= 1.0 - 0.18 * rim;
                // A small, dim highlight, on only some of the beads (picked by
                // where the bead sits), softened with the rest.
                vec2 beadCentre = floor(texelAt - place * beadRadius + 0.5);
                float picked = step(0.65, fract(sin(dot(beadCentre, vec2(12.9898, 78.233))) * 43758.5453));
                vec2 glintAt = place - vec2(-0.35, -0.4);
                float glintSize = 0.004 + soft * soft * 0.25;
                float glint = exp(-dot(glintAt, glintAt) / glintSize) * 0.004 / glintSize;
                lens += sky * glint * 0.5 * picked * smoothstep(3.0, 7.0, radiusOnScreen);
                seen = mix(behind, lens, inBead);
            }
        } else {
            inBead = fromCentre < 1.0 ? 1.0 : 0.0;
            film *= 1.0 - inBead;
        }
#else
        inBead = fromCentre < 1.0 ? 1.0 : 0.0;
        film *= 1.0 - inBead;
#endif
        float cover = max(inBead, film * 0.55);
        if (cover < 0.003) discard;
        rgb = seen;
        alpha = cover * throughGlass;
    } else if (rainBolt) {
        // A white-hot core a fraction of the segment wide in a soft blue glow;
        // the vertex alpha follows the strike's pulses.
        float across = abs(uv.x - 8.5) * 2.0;  // 0 on the line, 1 at the quad's edge
        float core = exp(-across * across / 0.012);
        float glow = exp(-across * across / 0.18);
        rgb = mix(vec3(0.55, 0.65, 1.0), vec3(1.0), core);
        alpha = clamp(core + glow * 0.55, 0.0, 1.0) * diffuse.a;
        if (alpha < 0.002) discard;
    } else if (rainPatch) {
        vec2 p = vec2(uv.x - 6.0, uv.y);
        float lands = 0.0;
#ifdef MW34_SOFT_EDGES
        // Each pixel stands for a point on flat ground at the patch's height;
        // it is drawn only where the surface seen there is that point (the
        // patch is drawn 0.6 m nearer than it stands, added back here).
        if ((flags & 1024u) != 0u && draw.softEdge.x > 0.0 && gl_FragCoord.z > 0.0) {
            float sceneDepth = texelFetch(softEdgeDepth, ivec2(gl_FragCoord.xy), 0).r;
            if (sceneDepth > 0.0) {
                float patchDistance = draw.softEdge.x / gl_FragCoord.z + 0.6;
                float sceneDistance = draw.softEdge.x / sceneDepth;
                // The game side's allowance for this patch (12 m at most).
                float tolerance = max(specular.b * 12.0, 0.2);
                lands = 1.0 - smoothstep(tolerance * 0.5, tolerance, abs(sceneDistance - patchDistance));
            }
        }
#endif
        // Ten drop impacts, each at its own offset in the splash clock. Rain on
        // soil or sand makes no ripples (those need standing water): each drop
        // throws a brief flick of spray and leaves a small dark wet spot that
        // fades. Every impact lands at a new seeded spot each life, so none
        // repeats in place. An impact is drawn at least about a pixel across;
        // a smaller one is drawn fainter instead.
        float seed = floor(specular.g * 255.0 + 0.5) + 1.0;
        float phase = clamp(specular.r, 0.0, 1.0);
        float cycle = floor(uv.y + 1e-4);
        p.y = clamp(uv.y - cycle, 0.0, 1.0);
        vec2 pixel = max(rainUvFwidth, vec2(1e-5));
        float footprint = max(pixel.x, pixel.y);
        float spray = 0.0, spot = 0.0;
        for (int k = 0; k < 10; ++k) {
            float offset = fract(sin(seed * 7.1300 + float(k) * 3.710) * 9631.17);
            float clock = phase + offset;
            float t = fract(clock);
            float life = cycle + floor(clock) + float(k) * 64.0;
            vec2 centre = vec2(fract(sin(seed * 12.9898 + life * 78.233) * 43758.5453),
                               fract(sin(seed * 39.3460 + life * 11.135) * 24634.6345)) * 0.84 + 0.08;
            float radius = max(0.02, 1.5 * footprint);
            float d = length(p - centre) / radius;
            spot = max(spot, (1.0 - smoothstep(0.4, 1.0, d)) * (1.0 - t));
            spray = max(spray, (1.0 - smoothstep(0.0, 0.8, d)) * (1.0 - smoothstep(0.0, 0.2, t)));
        }
        // Seen along the ground, a patch's pixels stretch into thin lines; fade
        // it out there instead of drawing streaks.
        float stretch = max(pixel.x, pixel.y) / max(min(pixel.x, pixel.y), 1e-6);
        float grazing = 1.0 - smoothstep(4.0, 8.0, stretch);
        float faint = clamp(0.03 / footprint, 0.5, 1.0) * lands * grazing;
        // The spray is a little lighter than the drops; the spot darkens the ground.
        vec3 sprayColour = min(diffuse.rgb * 1.2, vec3(1.0));
        float sprayAlpha = spray * 0.6;
        float spotAlpha = spot * 0.35;
        rgb = mix(vec3(0.0), sprayColour, sprayAlpha / max(sprayAlpha + spotAlpha, 1e-4));
        alpha = diffuse.a * min(sprayAlpha + spotAlpha, 0.6) * faint;
    } else if (rainCluster) {
        // Five thin streaks at seeded places across and along the quad, each a
        // pixel wide whatever the distance (the game side fades far ones).
        vec2 p = vec2(uv.x - 4.0, clamp(uv.y, 0.0, 1.0));
        float seed = floor(specular.g * 255.0 + 0.5) + 1.0;
        float streakLength = max(specular.b, 0.05);
        float pixel = max(rainUvFwidth.x, 1e-5);
        float sum = 0.0;
        for (int k = 0; k < 5; ++k) {
            float across = fract(sin(seed * 12.9898 + float(k) * 78.233) * 43758.5453);
            float start = fract(sin(seed * 39.3460 + float(k) * 11.135) * 24634.6345) * (1.0 - streakLength);
            float line = clamp(1.0 - abs(p.x - (0.1 + 0.8 * across)) / pixel, 0.0, 1.0);
            float t = (p.y - start) / streakLength;
            float ends = smoothstep(0.0, 0.12, t) * (1.0 - smoothstep(0.5, 1.0, t));
            sum += line * ends;
        }
        rgb = diffuse.rgb;
        alpha *= min(sum, 1.0);
    } else if (rainSplash) {
        vec2 p = vec2(uv.x - 2.0, uv.y);
        float phase = clamp(specular.r, 0.0, 1.0);
        float lands = 1.0;
#ifdef MW34_SOFT_EDGES
        // The game spreads splashes over a band of heights; only one whose
        // impact point lies on the surface seen there is drawn. The whole
        // splash reads the depth at that one point, so it shows or hides as
        // one. Its own depth is 0.6 m nearer than the impact point (so the
        // ground in front of the point does not cut its ring off).
        lands = 0.0;
        if ((flags & 1024u) != 0u && draw.softEdge.x > 0.0 && gl_FragCoord.z > 0.0 &&
            abs(rainStep.x) > 1e-6 && abs(rainStep.y) > 1e-6) {
            vec2 impact = gl_FragCoord.xy + vec2((0.5 - p.x) / rainStep.x, (0.75 - p.y) / rainStep.y);
            ivec2 limit = textureSize(softEdgeDepth, 0) - 1;
            float sceneDepth = texelFetch(softEdgeDepth, clamp(ivec2(impact), ivec2(0), limit), 0).r;
            if (sceneDepth > 0.0) {
                float splashDistance = draw.softEdge.x / gl_FragCoord.z + 0.6;
                float sceneDistance = draw.softEdge.x / sceneDepth;
                float tolerance = 0.35 + 0.025 * splashDistance;
                lands = 1.0 - smoothstep(tolerance * 0.6, tolerance, abs(sceneDistance - splashDistance));
            }
        }
#endif
        // A ring on the ground, seen at a slant, widening and fading.
        vec2 d = p - vec2(0.5, 0.75);
        float ringRadius = mix(0.08, 0.46, sqrt(phase));
        float r = length(vec2(d.x, d.y / 0.32));
        float ringWidth = (r - ringRadius) / 0.035;
        float ring = exp(-ringWidth * ringWidth) * (1.0 - phase);
        // A crown of droplets thrown up and out early in its life.
        float crown = 0.0;
        float height = 4.0 * phase * (1.0 - phase);
        for (int k = 0; k < 7; ++k) {
            float angle = float(k) * 0.8976 + 0.3;
            vec2 droplet = vec2(0.5 + cos(angle) * ringRadius * 0.9,
                                0.75 - (0.25 + 0.45 * (sin(angle * 1.7) * 0.5 + 0.5)) * height);
            vec2 offset = (p - droplet) * vec2(1.0, 0.8);
            crown += exp(-dot(offset, offset) / 0.0045);
        }
        // Soft and faint, a spray rather than separate beads.
        crown = min(crown * 0.55, 0.7) * (1.0 - smoothstep(0.3, 0.7, phase));
        rgb = min(diffuse.rgb * 1.1, vec3(1.0));
        alpha = diffuse.a * max(ring * 0.3, crown) * lands * 0.8;
    } else if (rain) {
        float across = abs(uv.x * 2.0 - 1.0);
        float along = clamp(uv.y, 0.0, 1.0);
        float profile = exp(-across * across * 3.0);
        // Brightest just behind the falling head, thinning towards the tail.
        float ends = smoothstep(0.0, 0.12, along) * (1.0 - smoothstep(0.5, 1.0, along));
        rgb = diffuse.rgb;
        alpha *= profile * ends;
    }
    // Missile exhaust (#895, renderer/missile_exhaust.hpp kExhaustFlag): an
    // untextured flame polygon whose UVs say where it is. v runs 0 at the
    // nozzle to 1 at the tail; u 0..1 across a ribbon, 2..3 across the glow.
    // It adds light (ONE, ONE), so its colour is its brightness.
    if ((flags & 8192u) != 0u && uv.x >= 16.0) {
        // An explosion flipbook frame (#939, mech3/blast.cpp): uv is the
        // frame's place on its sheet, plus 16 in u (the sampler wraps, so the
        // texel above was read from the right place). Specular green is how
        // far to blend towards the next frame and specular blue where that
        // frame is: 0 the next one along the row, 0.5 the first of the next
        // row, 1 the sheet's first frame (a looping clip). Frames are square
        // and 8 to a row. The texels are premultiplied (prepared_hud.cpp), so
        // they are mixed as they are and the colour divided out after.
        vec2 sheetSize = vec2(textureSize(image, 0));
        float rows = floor(sheetSize.y * 8.0 / sheetSize.x + 0.5);
        vec2 nextStep = specular.b > 0.75 ? vec2(-7.0 / 8.0, -(rows - 1.0) / rows)
                      : specular.b > 0.25 ? vec2(-7.0 / 8.0, 1.0 / rows)
                                          : vec2(1.0 / 8.0, 0.0);
        vec4 nextTexel = texture(image, uv + nextStep);
        vec4 mixed = mix(texel, nextTexel, specular.g);
        rgb = mixed.a > 0.0 ? mixed.rgb / mixed.a * diffuse.rgb : vec3(0.0);
        alpha = mixed.a * diffuse.a;
    } else if ((flags & 8192u) != 0u && uv.x >= 4.0) {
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
            // Smoke and dust: a soft, lumpy puff with no solid core, blended
            // by its opacity. As it ages the noise eats into it more and is
            // stretched upward, so an old puff is broken wisps, not a ball.
            // The colour stays the vertex colour, the same on every puff of a
            // blast, so overlapping puffs blend alike in either order; only
            // the opacity carries the noise.
            vec2 wispAt = vec2(noiseAt.x * 1.3, noiseAt.y * mix(1.3, 0.7, age));
            float n = blastFbm(wispAt);
            float edge = 1.0 - r - (n - 0.5) * mix(1.3, 2.0, age) - age * 0.5;
            float shape = smoothstep(0.05, 0.55, edge) * mix(0.2, 1.0, clamp(n * n * 1.8, 0.0, 1.0));
            float wisps = mix(1.0, smoothstep(0.35, 0.75, n), age);
            rgb = diffuse.rgb;
            alpha = diffuse.a * shape * wisps;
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
    applySoftSpriteEdge((rainSplash || rainPatch || onGlass) ? (flags & ~1024u) : flags, draw.softEdge,
                        softEdgeDepth, rgb, alpha);
#endif
    result = vec4(rgb, alpha);
}

void main() {
    vec4 visibility = radialVisibility(radialEye, ivec2(gl_FragCoord.xy), draw.mode.x);
    shadeScene();
    result.rgb = mix(visibility.rgb, result.rgb, visibility.a);
#ifdef MW34_SOFT_EDGES
    // Isolated wet effects reflection source mask replay (#1074):
    // softEdge.w < -0.5 selects the replay branch (-1 Light, -2 Fire). Blend is
    // disabled so we emit premultiplied RGB and discard effectively dark pixels
    // to avoid overwriting brighter overlapping sources.
    if (draw.softEdge.w < -0.5) {
        vec3 emission = draw.wetCamera1.x > 0.5 ? result.rgb : result.rgb * clamp(result.a, 0.0, 1.0);
        emission = max(emission, vec3(0.0));
        if (max(emission.r, max(emission.g, emission.b)) < 0.01) discard;
        if (draw.softEdge.w < -1.5) {
            if (!(draw.softEdge.x > 0.0 && gl_FragCoord.z > 0.0)) discard;
            result = vec4(emission, encodeFireDepth(draw.softEdge.x / gl_FragCoord.z));
        } else {
            result = vec4(emission, 0.0);
        }
    }
#endif
}
