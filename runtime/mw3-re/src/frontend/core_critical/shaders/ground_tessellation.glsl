// Ours (#1006, prototype): shared rules of the tessellated ground, used by the
// visible pass (native_ground.tesc/.tese) and the sun shadow pass
// (shadow_ground.tesc/.tese), so shadows come from the same displaced surface.
//
// Input patches are flat ground triangles from the terrain detail sidecar
// (terrain_detail.py), each at most about 23 m across. A patch corner's normal
// is 2 units long where the ground may move and 1 unit where it must stay
// (edges shared with other terrain, texture seams, open borders).
//
// No cracks: two patches sharing an edge must place every point of that edge
// identically. They do because
//  - an edge's tessellation factor depends only on its two end points and the
//    camera, combined in an order-independent way (groundEdgeFactor);
//  - a point on an edge is interpolated from the two end corners in an order
//    fixed by their positions, not by the patch's corner order
//    (groundInterpolate), and the tessellator gives both patches the same
//    weights for it;
//  - the "may move" weight along an edge depends only on that edge's end
//    corners and the point's position along it (groundMoveWeight).

// The largest displacement along the normal, metres (the owner's choice).
const float kGroundMaxDisplacement = 0.1;
// Tessellated triangle size: kGroundSegmentNear metres up close, growing by
// kGroundSegmentPerMetre for every metre of distance.
const float kGroundSegmentNear = 0.25;
const float kGroundSegmentPerMetre = 0.02;
// Displacement is full out to kGroundFadeStart metres and gone at
// kGroundFadeEnd; patches beyond that draw untessellated.
const float kGroundFadeStart = 60.0;
const float kGroundFadeEnd = 150.0;
// Width of the fade towards a fixed edge, as a fraction of the patch.
const float kGroundSeamFade = 0.25;

// Tessellation factor of one patch edge of length `edgeLength` whose middle is
// `distance` metres from the camera. Callers compute both from the edge's own
// end points with commutative operations ((a + b) * 0.5, length(a - b)).
float groundEdgeFactor(float edgeLength, float distance) {
    if (distance > kGroundFadeEnd + kGroundSegmentNear * 64.0)
        return 1.0;
    precise float segment = max(kGroundSegmentNear, distance * kGroundSegmentPerMetre);
    return clamp(edgeLength / segment, 1.0, 64.0);
}

// 1 up close, fading to 0 between kGroundFadeStart and kGroundFadeEnd metres.
float groundDistanceFade(float distance) {
    return 1.0 - smoothstep(kGroundFadeStart, kGroundFadeEnd, distance);
}

bool groundCornerMoves(vec3 normal) {
    return dot(normal, normal) > 2.25;
}

// True when corner a orders before corner b (by x, then y, then z).
bool groundBefore(vec3 a, vec3 b) {
    if (a.x != b.x) return a.x < b.x;
    if (a.y != b.y) return a.y < b.y;
    return a.z < b.z;
}

// Indices of the corners that carry weight in `b`, lowest position first, and
// how many there are (1 at a corner, 2 on an edge, 3 inside).
int groundActiveCorners(vec3 p[3], vec3 b, out int first, out int second) {
    first = 0;
    second = 1;
    if (b.x == 0.0) { first = 1; second = 2; }
    else if (b.y == 0.0) { first = 0; second = 2; }
    else if (b.z == 0.0) { first = 0; second = 1; }
    else return 3;
    if (b[first] == 0.0) return 1;  // also b[second] == 1: second is the corner
    if (b[second] == 0.0) { second = first; return 1; }
    if (groundBefore(p[second], p[first])) {
        int swap = first;
        first = second;
        second = swap;
    }
    return 2;
}

// Interpolates a corner attribute with the canonical order described above.
vec3 groundInterpolate3(vec3 p[3], vec3 value[3], vec3 b) {
    int first, second;
    int count = groundActiveCorners(p, b, first, second);
    if (count == 1) return value[second];
    precise vec3 result;
    if (count == 2) result = value[first] * b[first] + value[second] * b[second];
    else result = value[0] * b.x + value[1] * b.y + value[2] * b.z;
    return result;
}

vec2 groundInterpolate2(vec3 p[3], vec2 value[3], vec3 b) {
    int first, second;
    int count = groundActiveCorners(p, b, first, second);
    if (count == 1) return value[second];
    precise vec2 result;
    if (count == 2) result = value[first] * b[first] + value[second] * b[second];
    else result = value[0] * b.x + value[1] * b.y + value[2] * b.z;
    return result;
}

// 0 on a patch edge whose two end corners must stay and at a lone fixed
// corner, rising to 1 within kGroundSeamFade of them. Along a shared edge the
// value depends only on that edge's end corners and the point's weights, so
// the patches on both sides agree.
float groundMoveWeight(vec3 n[3], vec3 b) {
    bool moves[3] = bool[3](groundCornerMoves(n[0]), groundCornerMoves(n[1]),
                            groundCornerMoves(n[2]));
    float weight = 1.0;
    bool onFixedEdge[3] = bool[3](false, false, false);
    for (int corner = 0; corner < 3; ++corner) {
        int a = (corner + 1) % 3, c = (corner + 2) % 3;
        if (!moves[a] && !moves[c]) {
            // The edge opposite `corner` stays: fade towards it.
            weight *= smoothstep(0.0, kGroundSeamFade, b[corner]);
            onFixedEdge[a] = true;
            onFixedEdge[c] = true;
        }
    }
    for (int corner = 0; corner < 3; ++corner)
        if (!moves[corner] && !onFixedEdge[corner])
            weight *= smoothstep(0.0, kGroundSeamFade, 1.0 - b[corner]);
    return weight;
}

// The ground height at `uv`, -1 (deepest) to 1 (highest). The image wraps like
// the ground texture and has one level, already smoothed when it was made.
float groundHeight(sampler2D heights, vec2 uv) {
    return textureLod(heights, uv, 0.0).r * 2.0 - 1.0;
}

// The shading normal of the displaced ground: the flat normal tilted by the
// height's slope. `amplitude` is the displacement per unit of height there.
vec3 groundShadingNormal(sampler2D heights, vec3 p[3], vec2 uv[3], vec2 at, vec3 normal,
                         float amplitude) {
    vec3 edge1 = p[1] - p[0], edge2 = p[2] - p[0];
    vec2 step1 = uv[1] - uv[0], step2 = uv[2] - uv[0];
    float determinant = step1.x * step2.y - step2.x * step1.y;
    if (abs(determinant) < 1e-12 || amplitude == 0.0)
        return normal;
    // Surface directions of growing u and v.
    vec3 alongU = (edge1 * step2.y - edge2 * step1.y) / determinant;
    vec3 alongV = (edge2 * step1.x - edge1 * step2.x) / determinant;
    float area = dot(cross(alongU, alongV), normal);
    if (abs(area) < 1e-12)
        return normal;
    // Gradients of u and v across the surface.
    vec3 gradientU = cross(alongV, normal) / area;
    vec3 gradientV = cross(normal, alongU) / area;
    vec2 texel = 1.0 / vec2(textureSize(heights, 0));
    float slopeU = (groundHeight(heights, at + vec2(texel.x, 0.0)) -
                    groundHeight(heights, at - vec2(texel.x, 0.0))) / (2.0 * texel.x);
    float slopeV = (groundHeight(heights, at + vec2(0.0, texel.y)) -
                    groundHeight(heights, at - vec2(0.0, texel.y))) / (2.0 * texel.y);
    return normalize(normal - amplitude * (slopeU * gradientU + slopeV * gradientV));
}
