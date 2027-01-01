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
layout(location=6) in vec3 worldNormal;
layout(location=7) in vec3 worldPosition;
layout(location=8) in vec3 shadowPosition;
layout(location=9) noperspective in vec2 screenPos;
layout(location=10) in vec4 fogFactors;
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
 // Declared for the layout only (the vertex stages' skinning).
 uvec4 skin;
 // World rain (#997): wetness, porosity, unused, w = 1 when on for this draw.
 vec4 wet;
} sun;
#ifdef MW34_EFFECT_LIGHTING
struct EffectLight {vec4 start;vec4 end;vec4 color;};
layout(set=1,binding=2,std140) uniform EffectLighting {
 vec4 params;
 // 192: mw34::effects::capacity (effect_lighting.hpp, #913).
 EffectLight lights[192];
 vec4 shadowMeta[192];
 vec4 cones[192];
} effects;
layout(set = 1, binding = 4, std430) readonly buffer TileLists { uint words[]; }
tiles;
layout(set=1,binding=3) uniform sampler2D fixtureShadowAtlas;
float fixtureVisibility(int index,vec3 p,vec3 n){
 vec4 meta=effects.shadowMeta[index];if(meta.x<0.5)return 1.0;
 vec3 d=p+n*meta.w-effects.lights[index].start.xyz;
 vec3 magnitude=abs(d),facePosition;int face;
 if(magnitude.x>=magnitude.y&&magnitude.x>=magnitude.z){
  if(d.x>=0.0){face=0;facePosition=vec3(-d.z,-d.y,d.x);}
  else{face=1;facePosition=vec3(d.z,-d.y,-d.x);}
 }else if(magnitude.y>=magnitude.z){
  if(d.y>=0.0){face=2;facePosition=vec3(d.x,d.z,d.y);}
  else{face=3;facePosition=vec3(d.x,-d.z,-d.y);}
 }else{
  if(d.z>=0.0){face=4;facePosition=vec3(d.x,-d.y,d.z);}
  else{face=5;facePosition=vec3(-d.x,-d.y,-d.z);}
 }
 float nearPlane=meta.y,farPlane=meta.z;
 if(facePosition.z<=nearPlane||facePosition.z>=farPlane)return 1.0;
 float reference=farPlane/(farPlane-nearPlane)-farPlane*nearPlane/((farPlane-nearPlane)*facePosition.z)-0.00005;
 // shadowMeta.x is the light's atlas slot + 1 (fixture_shadow.hpp, #913).
 int tile=(int(meta.x+0.5)-1)*6+face;ivec2 atlas=textureSize(fixtureShadowAtlas,0);
 vec2 size=vec2(atlas)/vec2(16,24),origin=vec2(tile%16,tile/16)*size;
 vec2 local=(facePosition.xy/facePosition.z*.5+.5)*size;
 float visibility=0.0;
 for(int y=0;y<2;++y)for(int x=0;x<2;++x){
  vec2 pixel=origin+clamp(local+vec2(x,y)-.5,vec2(.5),size-.5);
  visibility+=reference<=texture(fixtureShadowAtlas,pixel/vec2(atlas)).r?1.0:0.0;
 }
 return visibility*.25;
}

vec3 effectIllumination(vec3 p,vec3 n){
 vec3 illumination=vec3(0);
 vec3 headlightIllumination=vec3(0);
 if (sun.tiledLights.w == 0u)
   return illumination;
 bool allLights = sun.tiledLights.w == 2u;
 uint base = 0u;
 uint count = uint(clamp(effects.params.x, 0.0, 192.0));
 if (!allLights) {
   uvec2 tile = uvec2(gl_FragCoord.xy) / 16u;
   if (any(greaterThanEqual(tile, sun.tiledLights.xy)))
     return illumination;
   base = sun.tiledLights.z + (tile.y * sun.tiledLights.x + tile.x) * 193u;  // capacity + 1
   count = min(tiles.words[base], 192u);
 }
 for (uint at = 0u; at < count; ++at) {
   int i;
   if (allLights)
     i = int(at);
   else
     i = int(tiles.words[base + 1u + at]);
   if (i < 0 || i >= min(int(effects.params.x), 192))
     continue;
   EffectLight l = effects.lights[i];
   vec3 delta;
   float spotFactor = 1.0;
   if (l.end.w > 1.5) { // 2 = spotlight; 1 remains a laser capsule endpoint.
     delta = l.start.xyz - p;
     vec3 dirToSurface = -delta * inversesqrt(max(dot(delta, delta), 1e-8));
     float cosAngle = dot(dirToSurface, l.end.xyz);
     if (effects.cones[i].z > 0.5) {
       // Tiny authored angles may have equal binary32 cosines: use their hard edge.
       float inner = effects.cones[i].x, outer = effects.cones[i].y;
       spotFactor = inner > outer ? smoothstep(outer, inner, cosAngle) : step(outer, cosAngle);
     } else
       spotFactor = clamp((cosAngle - 0.2) * 2.0, 0.0, 1.0);
   } else {
     vec3 segment = l.end.xyz - l.start.xyz;
     float den = dot(segment, segment);
     float t = den > 1e-8 ? clamp(dot(p - l.start.xyz, segment) / den, 0.0, 1.0) : 0.0;
     delta = l.start.xyz + t * segment - p;
   }
   float d2 = dot(delta, delta), r2 = l.start.w * l.start.w;
   if (d2 >= r2 || spotFactor <= 0.0)
     continue;
   float normD2 = d2 / r2;
   float attenuation = 1.0 - normD2;
   float diffuse = max(dot(n, delta * inversesqrt(max(d2, 1e-8))), 0.0);
   if (diffuse <= 0.0)
     continue;
   float visibility = fixtureVisibility(i, p, n);
   if (l.end.w > 1.5 && effects.cones[i].z > 0.5) {
     // Smooth distance falloff for headlights; shared rolloff below prevents multi-lamp washout.
     float falloff = (attenuation * attenuation) / (1.0 + 0.75 * normD2);
     headlightIllumination += l.color.rgb * (l.color.w * falloff * diffuse * spotFactor * visibility);
   } else {
     illumination += l.color.rgb * l.color.w * attenuation * attenuation * diffuse * spotFactor * visibility;
   }
 }
 float headlightPeak = max(headlightIllumination.r, max(headlightIllumination.g, headlightIllumination.b));
 if (headlightPeak > 0.0) {
   const float headlightBudget = 0.95;
   headlightIllumination *= headlightBudget / (headlightPeak + headlightBudget);
   illumination += headlightIllumination;
 }
 return illumination;
}

#ifndef MW3_HEADLIGHT_SURFACE_ONLY
bool clipHeadlightQuadratic(float a, float b, float c, inout float lower, inout float upper) {
    if (abs(a) < 1e-6) {
        if (abs(b) < 1e-6) {
            return c <= 0.0;
        }
        if (b > 0.0) {
            upper = min(upper, -c / (2.0 * b));
        } else {
            lower = max(lower, -c / (2.0 * b));
        }
        return upper > lower;
    }

    float d = b * b - a * c;
    if (d <= 0.0) {
        return a < 0.0;
    }

    float root = sqrt(d);
    float q = -b - (b >= 0.0 ? root : -root);
    float r0 = q / a;
    float r1 = c / q;
    float left = min(r0, r1);
    float right = max(r0, r1);

    if (a > 0.0) {
        lower = max(lower, left);
        upper = min(upper, right);
    } else {
        // Inside the axial slab the cone is convex, so only one side can remain.
        if (min(upper, left) > lower) {
            upper = min(upper, left);
        } else {
            lower = max(lower, right);
        }
    }

    return upper > lower;
}

bool clipHeadlightBeam(vec3 eyeOffset, vec3 rayAxis, vec3 beamAxis, float lengthLimit,
                       float baseRadius, float slope, inout float first, inout float last) {
    float z0 = dot(eyeOffset, beamAxis);
    float dz = dot(rayAxis, beamAxis);

    if (abs(dz) < 1e-6) {
        if (z0 < 0.0 || z0 > lengthLimit)
            return false;
    } else {
        float t0 = -z0 / dz;
        float t1 = (lengthLimit - z0) / dz;
        first = max(first, min(t0, t1));
        last = min(last, max(t0, t1));
    }

    if (last <= first) {
        return false;
    }

    float lower = 0.0;
    float upper = last - first;
    vec3 baseOffset = eyeOffset + rayAxis * first;
    float along = dot(baseOffset, beamAxis);
    float radius = baseRadius + slope * along;
    vec3 perp = baseOffset - along * beamAxis;
    vec3 velocity = rayAxis - dz * beamAxis;
    float growth = slope * dz;
    float a = dot(velocity, velocity) - growth * growth;
    float b = dot(perp, velocity) - radius * growth;
    float c = dot(perp, perp) - radius * radius;

    if (!clipHeadlightQuadratic(a, b, c, lower, upper)) {
        return false;
    }

    last = first + upper;
    first += lower;

    return last > first;
}

// Integrate only the clipped portion of each short haze cone in front of this surface.
// The receiver bounds the view ray, so the contribution cannot pass through it.
vec3 headlightBeamScatter(vec3 eye, vec3 receiver) {
    vec3 ray = receiver - eye;
    float rayLength = length(ray);
    if (rayLength <= 1e-4)
        return vec3(0.0);
    vec3 rayAxis = ray / rayLength;
    float weatherDensity = clamp(
        max(sun.weather.x, 0.0) + max(sun.weather.z, 0.0) + max(sun.weatherFog.x, 0.0),
        0.0, 1.0);
    // WorldZoom is also used by the HUD damage diagram, not only optical zoom,
    // so restrict the enhanced beam curve to MainWorld (skyEye.w == 1) and keep
    // the original dim haze curve for all auxiliary views (skyEye.w == 2).
    bool mainWorld = sun.skyEye.w < 1.5;
    float scatterGain = mainWorld ? mix(0.30, 0.48, weatherDensity)
                                  : mix(0.015, 0.029, weatherDensity);
    float scatterCap = mainWorld ? mix(0.18, 0.24, weatherDensity)
                                 : mix(0.012, 0.035, weatherDensity);
    float opticalDepthDivisor = mainWorld ? 3.5 : 2.0;
    vec3 scatter = vec3(0.0);
    const float beamLength = 28.0;
    const float coneSlope = 0.30;
    const int sampleCount = 4;
    int startIndex = max(int(effects.params.y), 0);
    int endIndex = min(int(effects.params.w), 192);
    for (int i = startIndex; i < endIndex; ++i) {
        if (effects.cones[i].w <= 0.5)
            continue;
        EffectLight lamp = effects.lights[i];
        bool surfacePoint = effects.cones[i].w > 1.5;
        float baseRadius = surfacePoint ? 0.24 : 0.16;
        float boundRadius = surfacePoint ? 16.5 : 16.45;
        vec3 startToEye = eye - lamp.start.xyz;
        vec3 centerToEye = startToEye - lamp.end.xyz * (0.5 * beamLength);
        float projection = dot(centerToEye, rayAxis);
        float discriminant = projection * projection - dot(centerToEye, centerToEye) + boundRadius * boundRadius;
        if (discriminant <= 0.0)
            continue;
        float halfChord = sqrt(discriminant);
        float first = max(0.0, -projection - halfChord);
        float last = min(rayLength, -projection + halfChord);
        if (last <= first)
            continue;
        // Clip to the exact truncated cone for both stock and replacement mounts so
        // non-intersecting rays reject early and four samples preserve near-mount detail.
        if (!clipHeadlightBeam(startToEye, rayAxis, lamp.end.xyz,
                               beamLength, baseRadius, coneSlope, first, last))
            continue;
        float stride = (last - first) * 0.25;
        float density = 0.0;
        for (int sampleIndex = 0; sampleIndex < sampleCount; ++sampleIndex) {
            vec3 offset = startToEye + rayAxis * (first + (float(sampleIndex) + 0.5) * stride);
            float along = dot(offset, lamp.end.xyz);
            if (along < 0.0 || along >= beamLength)
                continue;
            float radius = baseRadius + along * coneSlope;
            float radial = length(offset - lamp.end.xyz * along);
            float edge = 1.0 - smoothstep(radius * 0.3, radius, radial);
            float nearMount = surfacePoint ? 1.0 + 0.7 * (1.0 - smoothstep(0.0, 4.0, along)) : 1.0;
            density += nearMount * edge * (1.0 - smoothstep(8.0, beamLength, along));
        }
        float opticalDepth = density * stride;
        if (opticalDepth > 0.0) {
            float lampScatter = opticalDepth / (opticalDepth + opticalDepthDivisor);
            scatter += lamp.color.rgb * (lamp.color.w * lampScatter * scatterGain);
        }
    }
    float peak = max(scatter.r, max(scatter.g, scatter.b));
    if (peak > 0.0) {
        scatter *= scatterCap / (peak + scatterCap);
    }
    return scatter;
}
#endif
#endif

layout(set=0,binding=0) uniform sampler2D image;
layout(set=1,binding=1) uniform sampler2DShadow shadowMap;
// The scene depth copied before effect sprites (#892), at the render size.
layout(set=1,binding=5) uniform sampler2D softEdgeDepth;
layout(set=2,binding=0) uniform sampler2D normalMap;
layout(set=2,binding=1) uniform sampler2D heightMap;
layout(location=0) out vec4 result;
// mode.x flags: 1 flat, 2 perspective, 4 textured, 8 specular, 16 fog, 32 alpha test,
// 128 damage tint; 512 selects the textured alpha source for tinted model draws.
// Normally mode.y/z hold colour/alpha operations. With tint, mode.y packs RGB8
// and mode.z stores the float weight; bit 512 retains textured alpha selection.
// mode.w alpha function | reference << 8.
// TL draws push radialProjection and softEdge after mode (vk_scene TlPush);
// model draws push other data there and never set the soft-edge flags.
// softEdge: x the camera's near plane, y the fade distance, z the fireball
// brightness (#892, soft_sprite_edges.hpp).
layout(push_constant) uniform Push {
    vec4 target; vec4 fogColor; vec4 factor; uvec4 mode; vec4 radialProjection; vec4 softEdge;
} draw;
vec4 diffuse, specular, texel;
#include "parallax_material.glsl"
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
// Sun shadow map (replacement mechs only). Receivers offset along the
// geometric normal, then take nine bilinear depth comparisons (a 4x4 texel
// footprint). The edge of the sun-space region fades back to full light.
float sunShadow(vec3 N) {
    if(sun.sunColor.w>0.0){
        // Approximate penumbra width at a fixed 12 m caster-to-receiver reference
        // distance (world units / shadowParams.y world units per texel); shadows
        // therefore do not sharpen near contact points.
        const float referenceDistanceMeters=12.0;
        const float normalOffsetSlope=0.25;
        const float normalOffsetMaxScale=2.0;
        float filterRadius=clamp(
            tan(sun.sunColor.w)*referenceDistanceMeters/max(sun.shadowParams.y,1e-6),
            1.0,6.0);
        float ndl=clamp(dot(N,sun.direction.xyz),0.0,1.0);
        // Scale the receiver normal offset gently instead of by full filterRadius so
        // wider test discs do not erase mech contact shadows.
        float offsetScale=min(1.0+normalOffsetSlope*(filterRadius-1.0),normalOffsetMaxScale);
        vec4 q=vec4(shadowPosition+N*(sun.shadowParams.y*(1.5+2.0*(1.0-ndl))*offsetScale),1.0);
        vec3 s=vec3(dot(sun.shadow0,q),dot(sun.shadow1,q),dot(sun.shadow2,q));
        vec2 uv=s.xy*0.5+0.5;
        float edge=min(min(uv.x,uv.y),min(1.0-uv.x,1.0-uv.y));
        if(edge<=0.0||s.z>=1.0)return 1.0;
        vec2 texel=1.0/vec2(textureSize(shadowMap,0));
        float ref=s.z-sun.shadowParams.z,visible=0.0;
        const vec2 offsets[16]=vec2[16](
            vec2(0.333333,0.0),vec2(0.0,0.333333),vec2(-0.333333,0.0),vec2(0.0,-0.333333),
            vec2(1.0,0.0),vec2(0.866025,0.5),vec2(0.5,0.866025),vec2(0.0,1.0),
            vec2(-0.5,0.866025),vec2(-0.866025,0.5),vec2(-1.0,0.0),vec2(-0.866025,-0.5),
            vec2(-0.5,-0.866025),vec2(0.0,-1.0),vec2(0.5,-0.866025),vec2(0.866025,-0.5));
        for(int i=0;i<16;++i)visible+=texture(shadowMap,vec3(uv+offsets[i]*(filterRadius*texel),ref));
        return mix(1.0,visible/16.0,sun.shadowParams.w*smoothstep(0.0,0.05,edge));
    }
    float ndl=clamp(dot(N,sun.direction.xyz),0.0,1.0);
    vec4 q=vec4(shadowPosition+N*(sun.shadowParams.y*(1.5+2.0*(1.0-ndl))),1.0);
    vec3 s=vec3(dot(sun.shadow0,q),dot(sun.shadow1,q),dot(sun.shadow2,q));
    vec2 uv=s.xy*0.5+0.5;
    float edge=min(min(uv.x,uv.y),min(1.0-uv.x,1.0-uv.y));
    if(edge<=0.0||s.z>=1.0)return 1.0;
    vec2 texel=1.0/vec2(textureSize(shadowMap,0));
    float ref=s.z-sun.shadowParams.z,visible=0.0;
    for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x)visible+=texture(shadowMap,vec3(uv+vec2(x,y)*texel,ref));
    return mix(1.0,visible/9.0,sun.shadowParams.w*smoothstep(0.0,0.05,edge));
}
// Sky shading. View direction from the camera to the shaded point; "side" is
// 1 toward the sun's azimuth and 0 opposite. The glow concentrates around the
// sun and spreads along the sun-side horizon.
vec3 skyView() { return normalize(shadowPosition - sun.skyEye.xyz); }
// Exact per-pixel view ray for the TL sky dome/band (their far-plane z and rhw
// disagree, so interpolated positions bend per triangle).
vec3 skyRay() {
    vec3 c=vec3((screenPos.x-sun.projection.z)/sun.projection.x,(screenPos.y-sun.projection.w)/sun.projection.y,sun.extra.x);
    return normalize(vec3(dot(sun.normal0.xyz,c),dot(sun.normal1.xyz,c),dot(sun.normal2.xyz,c)));
}
float skySide(vec3 v) {
    vec2 a=v.xz,b=sun.direction.xz;float la=length(a),lb=length(b);
    return (la<1e-5||lb<1e-5)?0.5:clamp(0.5+0.5*dot(a/la,b/lb),0.0,1.0);
}
float skyGlowAmount(vec3 v,float side) {
    float angle=acos(clamp(dot(v,sun.direction.xyz),-1.0,1.0));
    return sun.skyGlow.a*(exp(-angle*sun.skyGrade.w)+0.35*side*side*side*exp(-max(v.y,0.0)*4.0));
}
float skyDiscCoverage(vec3 ray) {
    // sun.sunColor.w carries the opt-in light disc angular radius in radians.
    float radius=sun.sunColor.w;
    if(radius<=0.0)return 0.0;
    float angle=acos(clamp(dot(ray,sun.direction.xyz),-1.0,1.0));
    float edge=max(radius*0.10,1e-6);
    return clamp(1.0-smoothstep(radius-edge,radius+edge,angle),0.0,1.0);
}
vec3 skyDiscColor(vec3 ray,float visibility) {
    float coverage=skyDiscCoverage(ray);
    // Normalize the light colour to full peak brightness so a weak moon still reads
    // as a bright disc and strength tuning does not alter the disc's brightness.
    vec3 discHue=sun.sunColor.rgb/max(max(sun.sunColor.r,sun.sunColor.g),max(sun.sunColor.b,1e-4));
    return discHue*(coverage*visibility);
}
float skyDiscVisibility(vec3 ray,bool texturedDome) {
    if(sun.skyTint.w>1.5)return 1.0;

    // The untextured band has no cloud UVs. Share the overcast transmission
    // through the entire overlap, then ease into the dome's painted clouds.
    const float overcastTransmission=0.25;
    if(!texturedDome)return overcastTransmission;
    float overlapTop=sun.skyBlend.y;
    float transitionWidth=max(overlapTop-sun.skyBlend.x,1e-6);
    float textureWeight=smoothstep(overlapTop,overlapTop+transitionWidth,ray.y);

    // Cloud relief alpha scales relief strength, so use the raw colour luma.
    float brightness=dot(texel.rgb,vec3(0.2126,0.7152,0.0722));
    float cover=smoothstep(0.70,1.00,brightness);
    float sampledTransmission=mix(1.0,overcastTransmission,cover);
    return mix(overcastTransmission,sampledTransmission,textureWeight);
}
// Hash exact signed integer grid corners with deterministic 32-bit uint mixing
// so adjacent cells sharing a corner always produce identical values without
// floating-point regrouping seams (issue #1175).
float cloudHash(ivec2 cell) {
    uint h = uint(cell.x) * 374761393u + uint(cell.y) * 668265263u + 1442695041u;
    h = (h ^ (h >> 15u)) * 2246822519u;
    h = (h ^ (h >> 13u)) * 3266489917u;
    h ^= h >> 16u;
    return float(h >> 8u) * (1.0 / 16777216.0);
}
float cloudNoise(vec2 p) {
    ivec2 cell = ivec2(floor(p));
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float c00 = cloudHash(cell);
    float c10 = cloudHash(cell + ivec2(1, 0));
    float c01 = cloudHash(cell + ivec2(0, 1));
    float c11 = cloudHash(cell + ivec2(1, 1));
    return mix(mix(c00, c10, u.x), mix(c01, c11, u.x), u.y);
}
float cloudyNightCover(vec3 ray) {
    vec2 p=ray.xz/(max(ray.y,0.0)+0.35);
    float n=cloudNoise(p*2.6)*0.55+cloudNoise(p*5.4+vec2(7.3,2.9))*0.30+
            cloudNoise(p*11.0+vec2(13.1,19.7))*0.15;
    return smoothstep(0.28,0.78,n);
}
// The scene target may be RGB565: dither smooth sky/haze gradients by about
// one 5-bit step so they do not band into visible contours.
vec3 skyDither(vec3 c) {
    float n=fract(52.9829189*fract(dot(gl_FragCoord.xy,vec2(0.06711056,0.00583715))));
    return clamp(c+(n-0.5)/31.0,0.0,1.0);
}
vec3 hazeColor(vec3 v) {
    float side=skySide(v);
    return draw.fogColor.rgb*mix(sun.skyBlend.z,1.0,side)+sun.skyGlow.rgb*skyGlowAmount(v,side)*0.6;
}
// Cloud relief changes the existing cloud artwork's response around unity.
// The dome is never lit as a solid surface; a flat map preserves its color.
float cloudRelief(vec2 uv,vec3 ray) {
    vec4 map=texture(normalMap,uv);
    vec2 slope=(map.xy*255.0-128.0)/127.0;
    vec3 N=-ray;
    vec3 dp1=dFdx(ray),dp2=dFdy(ray);
    vec2 du1=dFdx(uv),du2=dFdy(uv);
    vec3 p2=cross(dp2,N),p1=cross(N,dp1);
    vec3 T=p2*du1.x+p1*du2.x,B=p2*du1.y+p1*du2.y;
    float d=max(dot(T,T),dot(B,B));
    if(d<=1e-30)return 1.0;
    vec3 change=(T*slope.x+B*slope.y)*inversesqrt(d);
    return clamp(1.0+dot(change,sun.direction.xyz)*sun.detail.y*map.a*.8,.7,1.3);
}
// Shared world XZ field makes water and the water side of surf follow one
// wave phase across texture boundaries. Normal alpha masks foam/sand at UV.
float surfMask(vec2 uv) {
    // Ripple RGB repeats, but atlas masks must clamp: at U=1, repeat would
    // blend the water edge back into sand from the other side of the atlas.
    ivec2 size=textureSize(normalMap,0);
    vec2 p=clamp(uv,0.0,1.0)*vec2(size)-.5;
    ivec2 a=ivec2(floor(p));vec2 f=fract(p);
    // Explicit clamped taps bypass the ripple sampler's repeating/anisotropic
    // footprint and its mip chain, including at exactly U/V=0 or 1.
    float aa=texelFetch(normalMap,clamp(a,ivec2(0),size-1),0).a;
    float ba=texelFetch(normalMap,clamp(a+ivec2(1,0),ivec2(0),size-1),0).a;
    float ab=texelFetch(normalMap,clamp(a+ivec2(0,1),ivec2(0),size-1),0).a;
    float bb=texelFetch(normalMap,clamp(a+ivec2(1,1),ivec2(0),size-1),0).a;
    return mix(mix(aa,ba,f.x),mix(ab,bb,f.x),f.y);
}
vec3 waterNormal(vec3 N,float mask) {
    vec2 p=worldPosition.xz*sun.detail.z;
    float time=sun.detailMotion.x;
    vec3 a=texture(normalMap,p+time*vec2(.12,.08)).xyz;
    vec3 b=texture(normalMap,p*2.0+time*vec2(-.06,.10)).xyz;
    vec2 slope=((a.xy*255.0-128.0)+.45*(b.xy*255.0-128.0))/127.0;
    // Fade small ripples below a pixel rather than shimmering at the horizon.
    float footprint=max(length(dFdx(p)),length(dFdy(p)))*float(textureSize(normalMap,0).x);
    float fade=1.0-smoothstep(2.0,10.0,footprint);
    return normalize(N+vec3(slope.x,0,slope.y)*(sun.detail.y*mask*fade));
}
// World rain (#997): smooth value noise for the wet layer's patches and streams.
float wetHash(vec2 p){return fract(sin(dot(p,vec2(127.1,311.7)))*43758.5453);}
float wetNoise(vec2 p){
    vec2 i=floor(p),f=fract(p);f=f*f*(3.0-2.0*f);
    return mix(mix(wetHash(i),wetHash(i+vec2(1,0)),f.x),mix(wetHash(i+vec2(0,1)),wetHash(i+vec2(1,1)),f.x),f.y);
}
vec3 surfaceBrdf(vec3 albedo, vec3 N, vec3 V, vec3 L, vec3 parameters) {
    float roughness = clamp(parameters.x, 0.045, 1.0);
    float reflectivity = parameters.y;
    float metallic = parameters.z;

    float alpha = roughness * roughness;
    float a2 = alpha * alpha;

    float NoV = clamp(dot(N, V), 0.0, 1.0);
    float NoL = clamp(dot(N, L), 0.0, 1.0);
    if (NoV <= 0.0 || NoL <= 0.0) return vec3(0.0);

    vec3 H = V + L;
    if (dot(H, H) < 1e-12) return vec3(0.0);
    H = normalize(H);

    float VoH = clamp(dot(V, H), 0.0, 1.0);
    float NoH = clamp(dot(N, H), 0.0, 1.0);

    float d = 1.0 + (a2 - 1.0) * NoH * NoH;
    float D = a2 / max(3.14159265359 * d * d, 1e-12);

    float G1V = 2.0 * NoV / (NoV + sqrt(a2 + (1.0 - a2) * NoV * NoV));
    float G1L = 2.0 * NoL / (NoL + sqrt(a2 + (1.0 - a2) * NoL * NoL));

    vec3 F0 = mix(vec3(reflectivity), albedo, metallic);
    vec3 F = F0 + (1.0 - F0) * pow(1.0 - VoH, 5.0);

    vec3 diffuse = (1.0 - F) * (1.0 - metallic) * albedo / 3.14159265359;
    vec3 spec = D * G1V * G1L * F / max(4.0 * NoV * NoL, 1e-7);

    return diffuse + spec;
}
void shadeScene() {
    uint flags = draw.mode.x;
    bool tinted = (flags & 128u) != 0u;
    uint colorOperation = tinted ? (4u | (2u << 8)) : draw.mode.y;
    uint alphaOperation = tinted ? ((flags & 512u) != 0u ? (2u | (2u << 8)) : 2u)
                                 : draw.mode.z;
    diffuse = (flags & 1u) != 0u ? colorFlat : colorSmooth;
    specular = (flags & 1u) != 0u ? specularFlat : specularSmooth;
    if (fogFactors.w > 1.5) {
        specular.a = clamp(fogFactors.x, 0.0, 1.0);
    } else if (fogFactors.w > 0.5) {
        // Clamp after interpolation, independently of flat colour/texture modes.
        // Keep specular alpha in range before texture arguments, weather and fog use it.
        vec3 amounts = clamp(fogFactors.xyz, 0.0, 1.0);
        specular.a = (1.0 - amounts.x * amounts.y) * (1.0 - amounts.z);
    }
    vec2 uv = (flags & 2u) != 0u ? uvPerspective : uvAffine;
    texel = (flags & 4u) != 0u ? texture(image, uv) : vec4(1.0);
    if(sun.skyBlend.w>2.99){ // Path debug: green per-frame TL terrain, blue GPU-kept world, magenta mech, yellow sky/haze-only.
        float k=sun.skyBlend.w-3.0;vec3 c=k<0.5?vec3(0.1,0.85,0.1):k<1.5?vec3(0.1,0.3,1.0):k<2.5?vec3(1.0,0.1,1.0):vec3(1.0,0.9,0.1);
        float lum=dot(operation(colorOperation).rgb,vec3(0.333));result=vec4(c*(0.55+0.6*lum),1.0);return;
    }
    if(sun.skyBlend.w>0.5&&sun.skyBlend.w<1.99){ // Sky debug: R dome, B horizon band, G haze-only, L lit; brightness = draw index.
        float k=fract(sun.skyBlend.w);
        result=vec4(sun.extra.w>1.5&&sun.extra.w<2.5?0.3+0.7*k:0.0,sun.extra.w>3.5?0.3+0.7*k:(sun.extra.w<1.5?0.15:0.0),sun.extra.w>2.5&&sun.extra.w<3.5?0.3+0.7*k:0.0,1.0);return;
    }
    if(sun.extra.w>1.5&&sun.extra.w<3.5){ // Sky dome (2) or horizon band (3).
        // Sealed maps have no natural sky. This also avoids evaluating
        // the valid interior horizon interval [0,0] through smoothstep.
        if(sun.skyTint.w>4.5&&sun.skyTint.w<5.5){
            result=vec4(0.0,0.0,0.0,operation(alphaOperation).a);return;
        }
        vec3 v=skyRay();float side=skySide(v);vec3 haze=hazeColor(v),c=haze;
        // The original sky is a textured cloud ring plus untextured far polygons, and one
        // of those covers the zenith (seen with MW34_SKY_DEBUG=1 on c1m1). The host routes
        // every untextured far polygon here as the "horizon band". Procedural sources
        // (skyTint.w 2..7) depend only on the view ray, not on cloud artwork, so the band
        // takes the dome's formula too. Otherwise the zenith polygon stays flat haze and
        // meets the dome's gradient at a hard polygon edge. Below horizon_low both equal
        // the haze, so the low horizon band is unchanged.
        bool proceduralSky=sun.skyTint.w>1.5;
        if(sun.extra.w<2.5||proceduralSky){
            bool cloudyNight=sun.skyTint.w>6.5;
            float cloudCover=0.0;
            vec3 base;
            if(cloudyNight){
                float height=pow(clamp(v.y,0.0,1.0),0.45);
                base=mix(vec3(0.12,0.16,0.26),vec3(0.015,0.025,0.055),height);
                base*=sun.skyTint.rgb*sun.skyGrade.x*mix(sun.skyGrade.y,1.0,pow(side,1.5));
                cloudCover=cloudyNightCover(v);
                vec3 cloudTint=mix(vec3(0.045,0.058,0.085),vec3(0.022,0.030,0.048),height);
                base=mix(base,cloudTint,cloudCover*0.78);
            }else if(sun.skyTint.w>5.5){
                // An opaque particulate canopy, not water-bearing storm clouds.
                float height=pow(clamp(v.y,0.0,1.0),0.45);
                base=mix(haze, sun.skyTint.rgb*sun.skyGrade.x*0.55, height);
            }else if(sun.skyTint.w>1.5){
                float height=pow(clamp(v.y,0.0,1.0),0.45);
                if(sun.skyTint.w>3.5)
                    base=mix(vec3(0.12,0.16,0.26),vec3(0.015,0.025,0.055),height);
                else if(sun.skyTint.w>2.5)
                    base=mix(vec3(0.36,0.42,0.60),vec3(0.13,0.18,0.33),height);
                else
                    base=mix(vec3(0.58,0.74,0.91),vec3(0.18,0.43,0.72),height);
                base*=sun.skyTint.rgb*sun.skyGrade.x*mix(sun.skyGrade.y,1.0,pow(side,1.5));
            }else{
                vec3 legacy=operation(colorOperation).rgb*sun.skyTint.rgb*sun.skyGrade.x*mix(sun.skyGrade.y,1.0,pow(side,1.5));
                if(sun.detail.x>2.5)legacy*=cloudRelief(uv,v);
                base=legacy;
            }
            float l=dot(base,vec3(0.2126,0.7152,0.0722));
            float glowAtten=cloudyNight?mix(1.0,0.6,cloudCover):1.0;
            base=mix(vec3(l),base,mix(sun.skyGrade.z,1.0,side))+sun.skyGlow.rgb*(skyGlowAmount(v,side)*glowAtten);
            if(sun.sunColor.w>0.0){
                float discVisibility=skyDiscVisibility(v,true);
                if(cloudyNight)discVisibility*=mix(0.85,0.35,cloudCover);
                base+=skyDiscColor(v,discVisibility);
            }
            // Elevation-only blend into the haze. Below horizon_low the dome equals the haze exactly,
            // matching the horizon band it overlaps at the same far depth.
            float f=smoothstep(sun.skyBlend.x,sun.skyBlend.y,v.y);
            c=mix(haze,base,f);
            if(sun.skyBlend.w>1.99&&sun.skyBlend.w<2.99)c=vec3(clamp(v.y*2.0,0.0,1.0),side,f); // Debug 2: R view height, G sun side, B dome blend.
        }else{
            if(sun.sunColor.w>0.0){
                float horizonFade=smoothstep(sun.skyBlend.x,sun.skyBlend.y,v.y);
                c+=skyDiscColor(v,skyDiscVisibility(v,false))*horizonFade;
            }
            if(sun.skyBlend.w>1.99&&sun.skyBlend.w<2.99)c=vec3(clamp(v.y*2.0,0.0,1.0),side,0.0);
        }
        result=vec4(skyDither(min(c,vec3(1.0))),operation(alphaOperation).a);return;
    }
    vec3 N;
    if(dot(worldNormal,worldNormal)<=1e-20){
        N=normalize(cross(dFdx(worldPosition),dFdy(worldPosition)));
        vec3 eye=sun.pomParams.x>0.5?sun.surfaceEye.xyz:vec3(sun.normal0.w,sun.normal1.w,sun.normal2.w);
        if(dot(N,eye-worldPosition)<0.0)N=-N;
    }else{
        N=normalize(worldNormal);
        if ((draw.mode.w & 0x80000000u) != 0u && !gl_FrontFacing) N=-N;
    }
    vec3 dp1 = dFdx(worldPosition);
    vec3 dp2 = dFdy(worldPosition);
    vec2 duv1 = dFdx(uv);
    vec2 duv2 = dFdy(uv);
    vec3 dp2perp = cross(dp2, N);
    vec3 dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float det = max(dot(T, T), dot(B, B));
    float uvArea = duv1.x * duv2.y - duv1.y * duv2.x;
    float uvScale = dot(duv1, duv1) * dot(duv2, duv2);
    // A rank-one chart can have a nonzero tangent but no invertible UV basis.
    // Compare relative area so normal mapping remains valid at small footprints.
    bool validBasis = uvScale > 0.0 && uvArea * uvArea > 1e-12 * uvScale;
    bool displacedMaterial = sun.pomParams.x > 0.5 && sun.pomParams.z != 0.0;
    if (displacedMaterial) {
        uv = pomTrace(uv, N, dp1, dp2, duv1, duv2);
        vec4 displacedTexel = (flags & 4u) != 0u ? textureGrad(image, uv, duv1, duv2) : vec4(1.0);
        // Relief shades the receiver only; alpha coverage keeps its original
        // sampling even for an unexpected non-opaque uploaded alpha channel.
        displacedTexel.a = texel.a;
        texel = displacedTexel;
    }
    if (sun.pomParams.w > 0.5) {
        result = pomEncodeUV(uv);
        return;
    }
    vec3 n;
    // Scale-independent: near the camera the per-pixel tangents are tiny but still valid
    // (an absolute 1e-10 cut-off dropped the normal map on nearby ground, leaving a flat band).
    bool waterDetail=sun.detail.x>.5&&sun.detail.x<2.5;
    float waterMask=waterDetail&&sun.detail.x>1.5?surfMask(uv):1.0;
    if(waterDetail){
        n=waterNormal(N,waterMask);
    }else if (validBasis && det > 1e-30) {
        float invmax = inversesqrt(det);
        // BWNRM2 encodes a neutral tangent as (128,128,255), not (127.5,127.5,255).
        vec3 normalTexel = displacedMaterial ? textureGrad(normalMap, uv, duv1, duv2).xyz
                                            : texture(normalMap, uv).xyz;
        vec3 map = max((normalTexel * 255.0 - 128.0) / 127.0, vec3(-1.0));
        // detailMotion.y: this image holds only red and green, so blue follows
        // from the normal's unit length (#1008, normal_storage.hpp).
        if (sun.detailMotion.y > 0.5) map.z = sqrt(max(0.0, 1.0 - dot(map.xy, map.xy)));
        float strength = max(sun.extra.y, 0.0);
        vec3 perturbation = vec3(map.xy * strength, map.z);
        vec3 n_tan = dot(perturbation,perturbation)>1e-8 ? normalize(perturbation) : vec3(0,0,1);
        vec3 mapped = T * (invmax * n_tan.x) + B * (invmax * n_tan.y) + N * n_tan.z;
        n = dot(mapped,mapped)>1e-20 ? normalize(mapped) : N;
    } else {
        n = N;
    }
    if(sun.extra.z>0.5){ // Shadow debug: R occlusion, G inside sun region, B sun-space depth bands.
        vec4 q=vec4(shadowPosition,1.0);vec3 s=vec3(dot(sun.shadow0,q),dot(sun.shadow1,q),dot(sun.shadow2,q));
        vec2 uv=s.xy*0.5+0.5;bool inside=all(greaterThan(uv,vec2(0.0)))&&all(lessThan(uv,vec2(1.0)));
        result=vec4(1.0-sunShadow(N),inside?0.6:0.0,fract(s.z*40.0),1.0);return;
    }
    float direct=max(dot(n,sun.direction.xyz),0.0);
    if(sun.shadowParams.x>0.5&&direct>0.0)direct*=sunShadow(N);
    // World Y is up; use the mapped normal so the fill follows surface detail.
    vec3 illumination;
    if(sun.hemisphere.w>0.5){
        vec3 fill=mix(sun.hemisphere.rgb,sun.ambient.rgb,0.5+0.5*n.y);
        illumination=fill+sun.sunColor.rgb*sun.direction.w*direct;
    }else{
        illumination=sun.ambient.rgb+sun.sunColor.rgb*sun.direction.w*direct;
    }
#ifdef MW34_EFFECT_LIGHTING
    // Original blended sprites retain their emission. Local lights use true
    // world positions, distinct from inverse-transpose normal coordinates.
    vec3 localLight=sun.detailMotion.w<0.0?vec3(0):effectIllumination(shadowPosition,n);
    vec3 rgb = operation(colorOperation).rgb*(sun.extra.w>3.5?
        (sun.detailMotion.w<0.0?vec3(1):vec3(sun.detailMotion.w)+localLight):illumination+localLight);
    float fixtureEmissive = max(draw.fogColor.w - 1.0, 0.0);
    if(fixtureEmissive > 0.0){
        vec3 baseCol = operation(colorOperation).rgb;
        float lum = dot(texel.rgb, vec3(0.299, 0.587, 0.114));
        float bulb = smoothstep(0.55, 0.9, lum);
        if(sun.emissionParams.x>0.5){
            float mask=0.0;vec2 t=fract(uv);
            vec2 feather=max(displacedMaterial ? abs(duv1)+abs(duv2) : fwidth(t),vec2(0.0005));
            for(int i=0;i<min(int(sun.emissionParams.x),32);++i){vec4 r=sun.emissionRegions[i];vec2 low=smoothstep(r.xy-feather,r.xy+feather,t);vec2 high=1.0-smoothstep(r.zw-feather,r.zw+feather,t);mask=max(mask,low.x*low.y*high.x*high.y);}
            bulb=mask*smoothstep(0.20,0.70,max(texel.r,max(texel.g,texel.b)));
        }
        rgb += texel.rgb * (fixtureEmissive * bulb);
    }
    if(sun.emissionParams.x <= 0.5 && sun.emissionParams.z > 0.5 && sun.extra.w <= 3.5){
        int lensCount = min(int(sun.emissionParams.z + 0.5), 8);
        for(int i = 0; i < lensCount; ++i){
            vec4 posRad = sun.emissionRegions[i * 3];
            vec4 dirTol = sun.emissionRegions[i * 3 + 1];
            vec4 colFade = sun.emissionRegions[i * 3 + 2];
            if(posRad.w <= 0.0 || dirTol.w <= 0.0 || colFade.w <= 0.0)
                continue;
            vec3 delta = shadowPosition - posRad.xyz;
            float axial = dot(delta, dirTol.xyz);
            float absAxial = abs(axial);
            vec3 radialVec = delta - dirTol.xyz * axial;
            float radialDist = length(radialVec);
            float facing = dot(N, dirTol.xyz);
            float facingWeight = smoothstep(0.2, 0.65, facing);
            float radialFalloff = 1.0 - smoothstep(posRad.w * 0.45, posRad.w, radialDist);
            float axialFalloff = 1.0 - smoothstep(dirTol.w * 0.5, dirTol.w, absAxial);
            float distanceToMount = length(delta);
            bool surfacePoint = sun.emissionParams.w > 0.5;
            // A picked point can glow on an angled panel even if the beam aims past it.
            float lensWeight = surfacePoint
                ? 1.0 - smoothstep(posRad.w * 0.45, posRad.w, distanceToMount)
                : radialFalloff * axialFalloff;
            float spillWeight = 1.0 - smoothstep(0.35, 1.35, distanceToMount);
            float armorSpill = 0.43 * max(0.0, spillWeight - lensWeight);
            float lensFacing = surfacePoint ? 1.0 : facingWeight;
            float spillFacing = surfacePoint ? mix(0.55, 1.0, facingWeight) : facingWeight;
            vec3 surfaceEmission = vec3(lensWeight * lensFacing) + texel.rgb * (armorSpill * spillFacing);
            rgb += colFade.rgb * colFade.w * surfaceEmission;
        }
    }
#else
    vec3 rgb = operation(colorOperation).rgb*(sun.extra.w>3.5?vec3(1.0):illumination);
#endif
    if(sun.surfaceParameters.w>.5 && sun.surfaceEye.w>.5){
        vec3 toEye=sun.surfaceEye.xyz-worldPosition;
        if(dot(toEye,toEye)>1e-12){
            vec3 albedo=operation(colorOperation).rgb;
            vec3 response=surfaceBrdf(clamp(albedo,vec3(0),vec3(1)),n,
                normalize(toEye),sun.direction.xyz,sun.surfaceParameters.xyz);
            // Replace only directional Lambert lighting. Preserve ambient,
            // local lights, emission, alpha, original specular and fog.
            rgb+=(response-albedo)*sun.sunColor.rgb*sun.direction.w*direct;
        }
    }
    if(waterDetail){
        vec3 eye=vec3(sun.normal0.w,sun.normal1.w,sun.normal2.w);
        vec3 V=normalize(eye-worldPosition),H=normalize(V+sun.direction.xyz);
        // Restrained sun reflection, masked off foam and sand; alpha and
        // original fog/specular still execute below without modification.
        float glint=pow(max(dot(n,H),0.0),80.0)*max(dot(n,sun.direction.xyz),0.0);
        rgb+=sun.sunColor.rgb*sun.direction.w*glint*.18*sun.detail.y*waterMask;
    }
    float wetness=max(sun.weather.x,0.0);
    if(wetness>0.01&&!waterDetail&&sun.extra.w<=3.5){
        rgb*=mix(1.0,0.74,wetness);
        vec3 eye=vec3(sun.normal0.w,sun.normal1.w,sun.normal2.w);
        vec3 V=normalize(eye-worldPosition),H=normalize(V+sun.direction.xyz);
        float wetGlint=pow(max(dot(n,H),0.0),28.0)*max(dot(n,sun.direction.xyz),0.0);
        rgb+=sun.sunColor.rgb*sun.direction.w*(wetGlint*0.32*wetness);
    }
    // World rain (#997, renderer/world_rain.hpp): an added layer, on only while
    // the optional world rain is on and the world is wet. Water darkens a
    // surface by filling its pores (porous ground much, painted metal little)
    // and lays a film on top that is smoother than the surface under it: it
    // fills the fine relief first (the low texels of a POM height map), is
    // thicker where the surface faces up (water runs off walls), and on steep
    // faces gathers into thin streams running down. The film reflects the sky
    // with a Fresnel slant and the sun sharply. wet.z is the rain clock
    // (seconds, wrapped) for the streams.
    if(sun.wet.w>0.5&&sun.wet.x>0.001&&!waterDetail&&sun.extra.w<=3.5){
        vec3 eye=vec3(sun.normal0.w,sun.normal1.w,sun.normal2.w);
        vec3 toEye=eye-worldPosition;
        float eyeDistance=length(toEye);
        // The cockpit's own inside (within a few metres of the eye) is under
        // the canopy and stays dry.
        float exposed=smoothstep(3.0,5.0,eyeDistance);
        float wet=clamp(sun.wet.x,0.0,1.0)*exposed,porosity=clamp(sun.wet.y,0.0,1.0);
        // While the world soaks, some patches are a little behind others.
        float patchy=wetNoise(worldPosition.xz*0.11)*0.6+wetNoise(worldPosition.xz*0.37)*0.4;
        wet*=clamp(1.15-0.5*patchy*(1.0-wet),0.0,1.0);
        float up=smoothstep(0.0,0.85,N.y);
        // Relief: the low texels of a POM height map hold water first.
        float relief=1.0;
        if(sun.pomParams.x>0.5){
            float height=textureGrad(heightMap,uv,duv1,duv2).r;
            relief=mix(1.25,0.7,smoothstep(0.25,0.75,height));
        }
        float soak=wet*mix(0.25,1.0,porosity);
        // Wet porous colour is darker and a little more saturated.
        vec3 dry=rgb;
        float lum=dot(dry,vec3(0.2126,0.7152,0.0722));
        float minCh=min(dry.r,min(dry.g,dry.b));
        float delta=lum-minCh;
        float extra=delta>1e-6?min(0.25*soak,max(minCh,0.0)/delta):0.0;
        rgb=mix(vec3(lum),dry,1.0+extra)*mix(1.0,0.42,soak);
        rgb=max(rgb,vec3(0.0));
        float film=clamp(wet*mix(0.3,1.0,up)*mix(1.0,0.55,porosity)*relief,0.0,1.0);
        // Streams on steep faces: thin vertical lines that crawl down.
        float steep=1.0-up;
        float streams=0.0;
        // Not on mechs (wet.w 2): they move, and world-fixed streams would
        // slide over them.
        if(steep>0.05&&wet>0.2&&sun.wet.w<1.5){
            vec2 across=vec2(dot(worldPosition.xz,vec2(0.8,0.6)),dot(worldPosition.xz,vec2(-0.6,0.8)));
            float column=across.x*3.1+across.y*1.7;
            float lane=wetNoise(vec2(column,0.5));
            float flow=fract(worldPosition.y*0.35+sun.wet.z*(0.4+0.5*lane)+lane*7.0);
            float line=smoothstep(0.55,0.95,lane)*smoothstep(0.0,0.15,flow)*(1.0-smoothstep(0.35,1.0,flow));
            float footprint=max(length(dp1),length(dp2));
            streams=line*steep*wet*(1.0-smoothstep(0.08,0.4,footprint));
            rgb*=1.0-0.25*streams;
            film=max(film,streams);
        }
        if(film>0.0&&eyeDistance>1e-6){
            vec3 V=toEye/eyeDistance;
            // Water fills the fine relief, so the film follows the smoother shape.
            vec3 NfRaw=mix(n,N,clamp(0.85*film,0.0,1.0));
            float NfLen2=dot(NfRaw,NfRaw);
            vec3 Nf=NfLen2>1e-12?NfRaw*inversesqrt(NfLen2):N;
            float NoV=clamp(dot(Nf,V),0.0,1.0);
            float fresnel=0.02+0.98*pow(1.0-NoV,5.0);
            // A thin film never turns the land into a mirror: capped, and a
            // porous surface holds less on top.
            fresnel=min(fresnel,mix(0.35,0.75,film));
            vec3 R=reflect(-V,Nf);
            vec3 skyReflection=hazeColor(normalize(vec3(R.x,abs(R.y)+0.05,R.z)));
            // The reflection replaces part of what is under it (energy kept).
            float reflectAmount=fresnel*film*(1.0-0.45*porosity);
            rgb=mix(rgb,skyReflection,reflectAmount);
            vec3 Hsum=V+sun.direction.xyz;
            float Hlen2=dot(Hsum,Hsum);
            if(Hlen2>1e-12){
                vec3 H=Hsum*inversesqrt(Hlen2);
                float glint=pow(max(dot(Nf,H),0.0),mix(80.0,400.0,film))*max(dot(Nf,sun.direction.xyz),0.0);
                rgb+=sun.sunColor.rgb*sun.direction.w*glint*film*1.2;
            }
        }
    }
    float shimmer=max(sun.weather.y,0.0);
    if(shimmer>0.01&&sun.extra.w<=3.5){
        float dFactor=clamp(length(worldPosition-vec3(sun.normal0.w,sun.normal1.w,sun.normal2.w))*0.0008,0.0,1.0);
        rgb+=vec3(0.07,0.06,0.04)*(shimmer*dFactor);
    }
    if(sun.weather.w>0.01&&sun.extra.w<=3.5){
        float lavaProx=clamp((90.0-shadowPosition.y)/110.0,0.0,1.0)*sun.weather.w;
        if(lavaProx>0.0){
            float upFacing=max(-n.y*0.6+0.4,0.0);
            rgb+=vec3(1.15,0.28,0.03)*(lavaProx*upFacing*1.5);
        }
    }
    if(sun.weatherFog.x>0.01&&sun.extra.w<=3.5){
        float hDiff=sun.weatherFog.y-shadowPosition.y;
        if(hDiff>0.0){
            float hFog=clamp(hDiff/90.0,0.0,1.0)*sun.weatherFog.x;
            float dist=length(worldPosition-vec3(sun.normal0.w,sun.normal1.w,sun.normal2.w));
            float vFog=1.0-exp(-dist*0.0016*hFog);
            rgb=mix(rgb,draw.fogColor.rgb,clamp(vFog,0.0,0.85));
        }
    }
    if(sun.weather.z>0.01&&sun.extra.w<=3.5){
        vec3 dustColor=vec3(0.66,0.52,0.34);
        float dustScatter=pow(max(dot(skyView(),sun.direction.xyz),0.0),3.0)*0.45;
        rgb=mix(rgb,dustColor+sun.sunColor.rgb*dustScatter,clamp(sun.weather.z*(1.0-specular.a),0.0,0.72));
    }
    if(sun.ambient.w>0.5)rgb=n*0.5+0.5;
    if (tinted) {
        vec3 tint = vec3(draw.mode.y & 255u, (draw.mode.y >> 8) & 255u,
                         (draw.mode.y >> 16) & 255u) / 255.0;
        rgb = mix(rgb, tint, uintBitsToFloat(draw.mode.z));
    }
    float alpha = operation(alphaOperation).a;
    if ((flags & 8u) != 0u) rgb = min(rgb + specular.rgb, 1.0);
    // Lift SDR shadows without moving black or the highlight endpoint.
    if (sun.weatherFog.z > 0.0 && sun.extra.w <= 1.5 &&
        sun.ambient.w <= 0.5 && sun.skyBlend.w <= 0.5 &&
        sun.detailMotion.w >= 0.0) {
        float peak = max(rgb.r, max(rgb.g, rgb.b));
        rgb *= 1.0 + sun.weatherFog.z * (1.0 - clamp(peak, 0.0, 1.0));
        peak = max(rgb.r, max(rgb.g, rgb.b));
        rgb *= 1.0 + sun.weatherFog.w * (1.0 - clamp(peak, 0.0, 1.0));
    }
    if ((flags & 16u) != 0u) rgb = sun.skyEye.w>0.5?skyDither(mix(hazeColor(skyView()), rgb, specular.a)):mix(draw.fogColor.rgb, rgb, specular.a);
    if ((flags & 32u) != 0u) {
        uint f = draw.mode.w & 255u;
        float r = float((draw.mode.w >> 8) & 255u) / 255.0;
        bool pass = f == 8u || (f == 2u && alpha < r) || (f == 3u && alpha == r) || (f == 4u && alpha <= r) ||
                    (f == 5u && alpha > r) || (f == 6u && alpha != r) || (f == 7u && alpha >= r);
        if (!pass) discard;
    }
#if defined(MW34_EFFECT_LIGHTING) && !defined(MW3_HEADLIGHT_SURFACE_ONLY)
    if (effects.params.w > effects.params.y && alpha >= 0.99 && sun.extra.w < 1.5 &&
        sun.skyEye.w > 0.5 && sun.detailMotion.w >= 0.0 && sun.ambient.w <= 0.5) {
        float headroom = clamp(1.0 - max(rgb.r, max(rgb.g, rgb.b)), 0.0, 1.0);
        if (headroom > 0.0) {
            rgb += headlightBeamScatter(sun.skyEye.xyz, shadowPosition) * headroom;
        }
    }
#endif
    // Effect sprites routed here by campaign haze (#892): the same fade and
    // fireball brightness as d3d_scene.frag's MW34_SOFT_EDGES variant.
    applySoftSpriteEdge(flags, draw.softEdge, softEdgeDepth, rgb, alpha);
    result = vec4(rgb, alpha);
}

void main() {
    vec4 visibility = radialVisibility(radialEye, ivec2(gl_FragCoord.xy), draw.mode.x);
    shadeScene();
    result.rgb = mix(visibility.rgb, result.rgb, visibility.a);
}
