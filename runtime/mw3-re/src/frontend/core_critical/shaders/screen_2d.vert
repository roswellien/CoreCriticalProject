#version 450
// Compact GPU-expanded screen-2D primitive vertex shader (#598).
// Per-instance 64-byte Screen2DRecord attributes expand into triangles via
// gl_VertexIndex and reuse d3d_scene.frag / soft_scene_frag without CPU TL lists.
layout(location=0) in vec4 data0;
layout(location=1) in vec4 data1;
layout(location=2) in vec4 data2;
layout(location=3) in uvec4 data3; // x=diffuse, y=specular, z=kind_flags, w=segment_count

layout(location=0) out vec2 uvPerspective;
layout(location=1) noperspective out vec2 uvAffine;
layout(location=2) out vec4 colorSmooth;
layout(location=3) flat out vec4 colorFlat;
layout(location=4) out vec4 specularSmooth;
layout(location=5) flat out vec4 specularFlat;
layout(location=10) out vec4 fogFactors;
layout(location=11) out vec4 radialEye;
layout(location=12) out vec3 radialScreen;

layout(push_constant) uniform Push {
    vec4 target;
    vec4 fogColor;
    vec4 factor;
    uvec4 mode;
    vec4 radialProjection;
    vec4 strokeClip;
    vec4 strokeViewport;
} draw;

const uint kKindRect = 0u;
const uint kKindQuad = 1u;
const uint kKindStrokeSegment = 2u;
const uint kKindStrokeCircle = 3u;
const uint kStrokeStartCap = 256u;
const uint kStrokeEndCap = 512u;
const uint kStrokeClosed = 1024u;
const float kHalfPi = 1.57079632679489661923;

vec4 unpackColor(uint c) {
    return vec4((c >> 16u) & 255u, (c >> 8u) & 255u, c & 255u, c >> 24u) / 255.0;
}

// Octant-reduced polynomial sin/cos on [0, pi/4] matching CPU double-precision
// std::cos/std::sin rounded to float (< 0.25 ULP) and exact at cardinal angles.
vec2 circleDir(uint seg, uint segments) {
    uint quarter = segments >> 2u;
    uint quadrant = seg / quarter;
    uint k = seg - quadrant * quarter;
    bool swapOctant = (k * 2u) > quarter;
    uint octK = swapOctant ? (quarter - k) : k;
    precise float x = kHalfPi * (float(octK) / float(quarter));
    precise float x2 = x * x;
    precise float s = x + x * x2 * (-0.1666666716337204 +
        x2 * (0.008333333767950535 +
        x2 * (-0.00019841270113829523 +
        x2 * 0.0000027557314297155244)));
    precise float c = 1.0 + x2 * (-0.5 +
        x2 * (0.0416666679084301 +
        x2 * (-0.0013888889225199819 +
        x2 * 0.000024801587642286904)));
    if (octK == 0u) {
        s = 0.0;
        c = 1.0;
    }
    float cosQ = swapOctant ? s : c;
    float sinQ = swapOctant ? c : s;
    if (quadrant == 0u)
        return vec2(cosQ, sinQ);
    if (quadrant == 1u)
        return vec2(-sinQ, cosQ);
    if (quadrant == 2u)
        return vec2(-cosQ, -sinQ);
    return vec2(sinQ, -cosQ);
}

// Emits one corner of a strip quad (p0, p1, p2, p3) as triangles (0,1,2) and (2,1,3).
void stripQuadCorner(uint corner,
                     vec2 p0, float a0,
                     vec2 p1, float a1,
                     vec2 p2, float a2,
                     vec2 p3, float a3,
                     out vec2 pos, out float alpha) {
    if (corner == 0u) {
        pos = p0;
        alpha = a0;
    } else if (corner == 1u) {
        pos = p1;
        alpha = a1;
    } else if (corner == 2u) {
        pos = p2;
        alpha = a2;
    } else if (corner == 3u) {
        pos = p2;
        alpha = a2;
    } else if (corner == 4u) {
        pos = p1;
        alpha = a1;
    } else {
        pos = p3;
        alpha = a3;
    }
}

void primitiveVertex(uint vid, out vec2 xy, out float z, out float rhw,
                     out vec4 color, out vec4 spec) {
    uint kind = data3.z & 255u;
    xy = vec2(0.0);
    z = 0.0;
    rhw = 1.0;
    color = unpackColor(data3.x);
    spec = unpackColor(data3.y);

    if (kind == kKindRect) {
        // Fan corners: (x0,y0), (x1,y0), (x1,y1), (x0,y1) -> triangles (0,1,2), (0,2,3).
        vec2 c0 = data0.xy;
        vec2 c1 = vec2(data0.z, data0.y);
        vec2 c2 = data0.zw;
        vec2 c3 = vec2(data0.x, data0.w);
        if (vid == 0u || vid == 3u) {
            xy = c0;
        } else if (vid == 1u) {
            xy = c1;
        } else if (vid == 2u || vid == 4u) {
            xy = c2;
        } else {
            xy = c3;
        }
        z = data1.x;
        rhw = data1.y > 0.0 ? data1.y : 1.0;
    } else if (kind == kKindQuad) {
        // General 4-corner fan: (0,1,2), (0,2,3), preserving per-corner depth.
        if (vid == 0u || vid == 3u) {
            xy = data0.xy;
            z = data2.x;
        } else if (vid == 1u) {
            xy = data0.zw;
            z = data2.y;
        } else if (vid == 2u || vid == 4u) {
            xy = data1.xy;
            z = data2.z;
        } else {
            xy = data1.zw;
            z = data2.w;
        }
        rhw = z > 0.0 ? z : 1.0;
    } else if (kind == kKindStrokeSegment) {
        vec2 p0 = data0.xy;
        vec2 p1 = data0.zw;
        precise float dx = p1.x - p0.x;
        precise float dy = p1.y - p0.y;
        precise float len = sqrt(dx * dx + dy * dy);
        precise float dirX = len > 0.0 ? (dx / len) : 1.0;
        precise float dirY = len > 0.0 ? (dy / len) : 0.0;
        bool startCap = (data3.z & kStrokeStartCap) != 0u;
        bool endCap = (data3.z & kStrokeEndCap) != 0u;
        bool isClosed = (data3.z & kStrokeClosed) != 0u;
        float feather = data2.x;
        vec2 scaleXY = vec2(1.0);

        precise vec2 corePos0;
        precise vec2 coreNeg0;
        precise vec2 corePos1;
        precise vec2 coreNeg1;
        precise vec2 outerPos0;
        precise vec2 outerNeg0;
        precise vec2 outerPos1;
        precise vec2 outerNeg1;

        if (startCap && endCap) {
            // Single line: mirror GpuHud::line's exact start + dir * along -/+ normal * across
            // evaluation order without FMA contraction.
            precise float startX = p0.x - dirX * 0.5;
            precise float startY = p0.y - dirY * 0.5;
            precise float coreLen = len + 1.0;
            precise float halfOuter = 0.5 + feather;
            precise float negHalfOuter = -0.5 - feather;
            precise float outerEnd = coreLen + feather;
            corePos0 = vec2(startX - dirY * 0.5, startY + dirX * 0.5) * scaleXY;
            coreNeg0 = vec2(startX + dirY * 0.5, startY - dirX * 0.5) * scaleXY;
            corePos1 = vec2((startX + dirX * coreLen) - dirY * 0.5,
                            (startY + dirY * coreLen) + dirX * 0.5) * scaleXY;
            coreNeg1 = vec2((startX + dirX * coreLen) + dirY * 0.5,
                            (startY + dirY * coreLen) - dirX * 0.5) * scaleXY;
            outerPos0 = vec2((startX + dirX * (-feather)) - dirY * halfOuter,
                             (startY + dirY * (-feather)) + dirX * halfOuter) * scaleXY;
            outerNeg0 = vec2((startX + dirX * (-feather)) - dirY * negHalfOuter,
                             (startY + dirY * (-feather)) + dirX * negHalfOuter) * scaleXY;
            outerPos1 = vec2((startX + dirX * outerEnd) - dirY * halfOuter,
                             (startY + dirY * outerEnd) + dirX * halfOuter) * scaleXY;
            outerNeg1 = vec2((startX + dirX * outerEnd) - dirY * negHalfOuter,
                             (startY + dirY * outerEnd) + dirX * negHalfOuter) * scaleXY;
        } else {
            precise float halfOuter = 0.5 + feather;
            precise float nx = -dirY;
            precise float ny = dirX;
            if (startCap) {
                corePos0 = vec2((p0.x - dirX * 0.5) + nx * 0.5,
                                (p0.y - dirY * 0.5) + ny * 0.5) * scaleXY;
                coreNeg0 = vec2((p0.x - dirX * 0.5) - nx * 0.5,
                                (p0.y - dirY * 0.5) - ny * 0.5) * scaleXY;
                outerPos0 = vec2((p0.x - dirX * halfOuter) + nx * halfOuter,
                                 (p0.y - dirY * halfOuter) + ny * halfOuter) * scaleXY;
                outerNeg0 = vec2((p0.x - dirX * halfOuter) - nx * halfOuter,
                                 (p0.y - dirY * halfOuter) - ny * halfOuter) * scaleXY;
            } else {
                vec2 m0 = data1.xy;
                corePos0 = vec2(p0.x + m0.x * 0.5, p0.y + m0.y * 0.5) * scaleXY;
                coreNeg0 = vec2(p0.x - m0.x * 0.5, p0.y - m0.y * 0.5) * scaleXY;
                outerPos0 = vec2(p0.x + m0.x * halfOuter, p0.y + m0.y * halfOuter) * scaleXY;
                outerNeg0 = vec2(p0.x - m0.x * halfOuter, p0.y - m0.y * halfOuter) * scaleXY;
            }
            if (endCap) {
                corePos1 = vec2((p1.x + dirX * 0.5) + nx * 0.5,
                                (p1.y + dirY * 0.5) + ny * 0.5) * scaleXY;
                coreNeg1 = vec2((p1.x + dirX * 0.5) - nx * 0.5,
                                (p1.y + dirY * 0.5) - ny * 0.5) * scaleXY;
                outerPos1 = vec2((p1.x + dirX * halfOuter) + nx * halfOuter,
                                 (p1.y + dirY * halfOuter) + ny * halfOuter) * scaleXY;
                outerNeg1 = vec2((p1.x + dirX * halfOuter) - nx * halfOuter,
                                 (p1.y + dirY * halfOuter) - ny * halfOuter) * scaleXY;
            } else {
                vec2 m1 = data1.zw;
                corePos1 = vec2(p1.x + m1.x * 0.5, p1.y + m1.y * 0.5) * scaleXY;
                coreNeg1 = vec2(p1.x - m1.x * 0.5, p1.y - m1.y * 0.5) * scaleXY;
                outerPos1 = vec2(p1.x + m1.x * halfOuter, p1.y + m1.y * halfOuter) * scaleXY;
                outerNeg1 = vec2(p1.x - m1.x * halfOuter, p1.y - m1.y * halfOuter) * scaleXY;
            }
        }

        uint quadIndex = vid / 6u;
        uint corner = vid % 6u;
        float alpha = 1.0;
        vec2 outPos = vec2(0.0);
        if (quadIndex == 0u) {
            stripQuadCorner(corner,
                            corePos0, 1.0, coreNeg0, 1.0,
                            corePos1, 1.0, coreNeg1, 1.0,
                            outPos, alpha);
        } else if (quadIndex == 1u) {
            stripQuadCorner(corner,
                            corePos0, 1.0, outerPos0, 0.0,
                            corePos1, 1.0, outerPos1, 0.0,
                            outPos, alpha);
        } else if (quadIndex == 2u) {
            // Match CPU strip diagonal: open lines/polylines traverse the negative
            // edge in reverse (p1 -> p0); closed polylines traverse forward (p0 -> p1).
            if (isClosed) {
                stripQuadCorner(corner,
                                coreNeg0, 1.0, outerNeg0, 0.0,
                                coreNeg1, 1.0, outerNeg1, 0.0,
                                outPos, alpha);
            } else {
                stripQuadCorner(corner,
                                coreNeg1, 1.0, outerNeg1, 0.0,
                                coreNeg0, 1.0, outerNeg0, 0.0,
                                outPos, alpha);
            }
        } else if (quadIndex == 3u) {
            if (startCap) {
                // Match CPU strip diagonal: core[3], outer[3], core[0], outer[0].
                stripQuadCorner(corner,
                                coreNeg0, 1.0, outerNeg0, 0.0,
                                corePos0, 1.0, outerPos0, 0.0,
                                outPos, alpha);
            } else {
                outPos = corePos0;
                alpha = 0.0;
            }
        } else {
            if (endCap) {
                stripQuadCorner(corner,
                                corePos1, 1.0, outerPos1, 0.0,
                                coreNeg1, 1.0, outerNeg1, 0.0,
                                outPos, alpha);
            } else {
                outPos = corePos1;
                alpha = 0.0;
            }
        }
        xy = outPos;
        color.a = alpha;
    } else if (kind == kKindStrokeCircle) {
        vec2 center = data0.xy;
        float radius = data0.z;
        float feather = data0.w;
        vec2 scaleXY = vec2(1.0);
        uint segments = max(data3.w, 4u);
        // Ring-major order matches GpuHud::circle (all core, then inner feather, then outer).
        uint vertsPerRing = segments * 6u;
        uint ring = vid / vertsPerRing;
        uint inRing = vid - ring * vertsPerRing;
        uint seg = inRing / 6u;
        uint corner = inRing - seg * 6u;
        uint nextSeg = (seg + 1u == segments) ? 0u : (seg + 1u);
        vec2 d0 = circleDir(seg, segments);
        vec2 d1 = circleDir(nextSeg, segments);

        precise float inner = radius - 0.5;
        precise float outer = radius + 0.5;
        precise float rIn = inner;
        precise float rOut = outer;
        float alphaIn = 1.0;
        float alphaOut = 1.0;
        if (ring == 1u) {
            rIn = max(0.0, inner - feather);
            rOut = inner;
            alphaIn = 0.0;
            alphaOut = 1.0;
        } else if (ring == 2u) {
            rIn = outer;
            rOut = outer + feather;
            alphaIn = 1.0;
            alphaOut = 0.0;
        }
        precise vec2 pIn0 = vec2(center.x + d0.x * rIn, center.y + d0.y * rIn) * scaleXY;
        precise vec2 pOut0 = vec2(center.x + d0.x * rOut, center.y + d0.y * rOut) * scaleXY;
        precise vec2 pIn1 = vec2(center.x + d1.x * rIn, center.y + d1.y * rIn) * scaleXY;
        precise vec2 pOut1 = vec2(center.x + d1.x * rOut, center.y + d1.y * rOut) * scaleXY;
        float alpha = 1.0;
        vec2 outPos = vec2(0.0);
        stripQuadCorner(corner,
                        pIn0, alphaIn, pOut0, alphaOut,
                        pIn1, alphaIn, pOut1, alphaOut,
                        outPos, alpha);
        xy = outPos;
        color.a = alpha;
    }
}

// The CPU reference clips each stroke triangle, rounds intersection alpha to
// RGB8, then triangulates the resulting polygon. A scissor alone misses that
// quantization and changes feather pixels. Repeat those operations on the GPU.
vec3 clippedStrokeVertex(uint vertex) {
    uint triangle = vertex / 15u;
    uint fanTriangle = (vertex % 15u) / 3u;
    uint fanCorner = vertex % 3u;
    precise vec3 polygon[8];
    precise vec3 scratch[8];
    for (uint i = 0u; i < 3u; ++i) {
        vec2 xy;
        float z, rhw;
        vec4 color, spec;
        primitiveVertex(triangle * 3u + i, xy, z, rhw, color, spec);
        polygon[i] = vec3(xy, color.a * 255.0);
    }
    uint count = 3u;
    for (uint plane = 0u; plane < 4u && count >= 3u; ++plane) {
        uint axis = plane < 2u ? 0u : 1u;
        bool minimum = (plane & 1u) == 0u;
        float bound = draw.strokeClip[plane];
        precise vec3 previous = polygon[count - 1u];
        precise float previousDistance = minimum ? previous[axis] - bound
                                                 : bound - previous[axis];
        uint outputCount = 0u;
        for (uint i = 0u; i < count; ++i) {
            precise vec3 current = polygon[i];
            precise float currentDistance = minimum ? current[axis] - bound
                                                    : bound - current[axis];
            if ((previousDistance >= 0.0) != (currentDistance >= 0.0)) {
                precise float denominator = previousDistance - currentDistance;
                precise float fraction = denominator != 0.0 ? previousDistance / denominator : 0.0;
                precise vec3 intersection = previous + (current - previous) * fraction;
                intersection[axis] = bound;
                scratch[outputCount++] = intersection;
            }
            if (currentDistance >= 0.0)
                scratch[outputCount++] = current;
            previous = current;
            previousDistance = currentDistance;
        }
        count = outputCount;
        for (uint i = 0u; i < count; ++i)
            polygon[i] = scratch[i];
    }
    uint uniqueCount = 0u;
    for (uint i = 0u; i < count; ++i) {
        vec3 value = polygon[i];
        value.xy = clamp(value.xy, draw.strokeClip.xz, draw.strokeClip.yw);
        value.z = floor(clamp(value.z, 0.0, 255.0) + 0.5);
        if (uniqueCount == 0u || any(notEqual(value, scratch[uniqueCount - 1u])))
            scratch[uniqueCount++] = value;
    }
    if (uniqueCount > 1u && all(equal(scratch[0], scratch[uniqueCount - 1u])))
        --uniqueCount;
    if (uniqueCount < 3u || fanTriangle + 2u >= uniqueCount)
        return vec3(0.0);
    uint index = fanCorner == 0u ? 0u : fanTriangle + fanCorner;
    return scratch[index];
}

void main() {
    uint kind = data3.z & 255u;
    precise vec2 xy;
    float z, rhw;
    vec4 color, spec;
    if (kind == kKindStrokeSegment || kind == kKindStrokeCircle) {
        vec3 vertex = clippedStrokeVertex(uint(gl_VertexIndex));
        // append_draw rounds the product, then divides on the CPU. A native GPU
        // reciprocal approximation can move a fractional-density corner by one ULP
        // and change feather blending. Correct its residual before rasterization.
        precise vec2 numerator = (vertex.xy - draw.strokeViewport.xy) * draw.target.xy;
        precise vec2 quotient = numerator / draw.strokeViewport.zw;
        precise vec2 remainder = fma(-quotient, draw.strokeViewport.zw, numerator);
        xy = fma(remainder, 1.0 / draw.strokeViewport.zw, quotient);
        z = 0.0;
        rhw = 1.0;
        color = unpackColor(data3.x);
        color.a = vertex.z / 255.0;
        spec = unpackColor(data3.y);
    } else {
        primitiveVertex(uint(gl_VertexIndex), xy, z, rhw, color, spec);
    }

    fogFactors = vec4(0.0);
    // Exact same D3D half-pixel projection as d3d_scene.vert.
    float w = 1.0 / rhw;
    vec2 ndc = (xy + draw.target.z) / draw.target.xy * 2.0 - 1.0;
    gl_Position = vec4(ndc * w, z * w, w);
    vec2 offset = (xy - draw.radialProjection.zw) * draw.radialProjection.xy;
    radialScreen = gl_Position.xyw;
    radialEye = vec4(offset, draw.target.w, z) * w;
    gl_PointSize = 1.0;
    uvPerspective = vec2(0.0);
    uvAffine = vec2(0.0);
    colorSmooth = colorFlat = color;
    specularSmooth = specularFlat = spec;
}
