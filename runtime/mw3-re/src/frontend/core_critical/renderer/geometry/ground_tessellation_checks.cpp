// Ours (#1006): shared patch edges get bit-identical tessellation inputs.
//
// The tessellated ground (shaders/ground_tessellation.glsl, native_ground.*,
// shadow_ground.*) has no cracks only if the two patches sharing an edge
// compute that edge's tessellation factor, its points and its "may move"
// weight bit for bit the same, whatever their corner order. This check runs
// the shader's rules, written out below with the same float operations and
// no contraction into fused multiply-adds (the shader marks them precise),
// over random patch pairs, cameras and corner orders, and compares bits. It
// also reads the shader's constants so the two copies cannot drift apart.
//
// What it does not cover: the GPU's tessellator must place an edge's points
// at the same weights from both sides, which the Vulkan specification
// requires (tessellation invariance) and the low-sun visual check confirms.

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>

#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

namespace {

struct Vec3 {
    float x, y, z;
    float operator[](int i) const { return i == 0 ? x : i == 1 ? y : z; }
};
Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float length(Vec3 a) { return std::sqrt(dot(a, a)); }

// The shader's constants, read from ground_tessellation.glsl.
struct Rules {
    float segment_near{}, segment_per_metre{}, fade_end{}, seam_fade{};
};

float shader_constant(const std::string &source, const std::string &name) {
    const std::string marker = "const float " + name + " = ";
    const auto at = source.find(marker);
    if (at == std::string::npos)
        throw std::runtime_error("ground_tessellation.glsl has no " + name);
    return std::stof(source.substr(at + marker.size()));
}

Rules read_rules(const char *path) {
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error(std::string("cannot read ") + path);
    std::stringstream text;
    text << file.rdbuf();
    const std::string source = text.str();
    return {shader_constant(source, "kGroundSegmentNear"),
            shader_constant(source, "kGroundSegmentPerMetre"),
            shader_constant(source, "kGroundFadeEnd"), shader_constant(source, "kGroundSeamFade")};
}

float clampf(float value, float low, float high) {
    return value < low ? low : value > high ? high : value;
}

float smoothstepf(float edge0, float edge1, float value) {
    const float t = clampf((value - edge0) / (edge1 - edge0), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

// groundEdgeFactor
float edge_factor(const Rules &rules, float edge_length, float distance) {
    if (distance > rules.fade_end + rules.segment_near * 64.f)
        return 1.f;
    const float segment = std::fmax(rules.segment_near, distance * rules.segment_per_metre);
    return clampf(edge_length / segment, 1.f, 64.f);
}

// cameraSpace in native_ground.tesc: one corner's camera-space position.
Vec3 camera_space(const std::array<float, 12> &rows, Vec3 p) {
    auto row = [&](int r) {
        return rows[4 * r] * p.x + rows[4 * r + 1] * p.y + rows[4 * r + 2] * p.z + rows[4 * r + 3];
    };
    return {row(0), row(1), row(2)};
}

// edgeFactor in native_ground.tesc.
float visible_factor(const Rules &rules, const std::array<float, 12> &rows, Vec3 first,
                     Vec3 second) {
    const Vec3 middle = (camera_space(rows, first) + camera_space(rows, second)) * 0.5f;
    return edge_factor(rules, length(first - second), length(middle));
}

// edgeFactor in shadow_ground.tesc.
float shadow_factor(const Rules &rules, Vec3 eye, Vec3 first, Vec3 second) {
    const Vec3 middle = (first + second) * 0.5f;
    return edge_factor(rules, length(first - second), length(middle - eye));
}

bool before(Vec3 a, Vec3 b) {
    if (a.x != b.x) return a.x < b.x;
    if (a.y != b.y) return a.y < b.y;
    return a.z < b.z;
}

// groundActiveCorners: the corners carrying weight in `b`, lowest position
// first, and how many there are.
int active_corners(const std::array<Vec3, 3> &p, const std::array<float, 3> &b, int &first,
                   int &second) {
    first = 0;
    second = 1;
    if (b[0] == 0.f) { first = 1; second = 2; }
    else if (b[1] == 0.f) { first = 0; second = 2; }
    else if (b[2] == 0.f) { first = 0; second = 1; }
    else return 3;
    if (b[first] == 0.f) return 1;
    if (b[second] == 0.f) { second = first; return 1; }
    if (before(p[second], p[first]))
        std::swap(first, second);
    return 2;
}

// groundInterpolate3. Without fused multiply-adds a two-term sum is the same
// in either order; the shader marks it precise, but the canonical order also
// keeps it identical if a compiler fused one product into the addition. This
// mirror fuses on purpose, the worst case, so the check shows the canonical
// order is what makes both sides agree.
Vec3 interpolate(const std::array<Vec3, 3> &corners, const std::array<Vec3, 3> &values,
                 const std::array<float, 3> &b) {
    int first, second;
    const int count = active_corners(corners, b, first, second);
    if (count == 1) return values[second];
    if (count == 2) {
        const Vec3 a = values[first], c = values[second];
        const float wa = b[first], wc = b[second];
        return {std::fma(a.x, wa, c.x * wc), std::fma(a.y, wa, c.y * wc),
                std::fma(a.z, wa, c.z * wc)};
    }
    return values[0] * b[0] + values[1] * b[1] + values[2] * b[2];
}

// The six corner orders of a patch, as index permutations.
constexpr int kOrders[6][3] = {{0, 1, 2}, {1, 2, 0}, {2, 0, 1}, {0, 2, 1}, {2, 1, 0}, {1, 0, 2}};

template <typename T> std::array<T, 3> reorder(const std::array<T, 3> &values, int order) {
    return {values[kOrders[order][0]], values[kOrders[order][1]], values[kOrders[order][2]]};
}

bool moves(Vec3 normal) { return dot(normal, normal) > 2.25f; }

// groundMoveWeight
float move_weight(const Rules &rules, const std::array<Vec3, 3> &normals,
                  const std::array<float, 3> &b) {
    const bool corner_moves[3] = {moves(normals[0]), moves(normals[1]), moves(normals[2])};
    float weight = 1.f;
    bool on_fixed_edge[3] = {false, false, false};
    for (int corner = 0; corner < 3; ++corner) {
        const int a = (corner + 1) % 3, c = (corner + 2) % 3;
        if (!corner_moves[a] && !corner_moves[c]) {
            weight *= smoothstepf(0.f, rules.seam_fade, b[corner]);
            on_fixed_edge[a] = on_fixed_edge[c] = true;
        }
    }
    for (int corner = 0; corner < 3; ++corner)
        if (!corner_moves[corner] && !on_fixed_edge[corner])
            weight *= smoothstepf(0.f, rules.seam_fade, 1.f - b[corner]);
    return weight;
}

bool same_bits(float a, float b) { return std::memcmp(&a, &b, sizeof a) == 0; }
bool same_bits(Vec3 a, Vec3 b) {
    return same_bits(a.x, b.x) && same_bits(a.y, b.y) && same_bits(a.z, b.z);
}

void require(bool condition, const std::string &message) {
    if (!condition)
        throw std::runtime_error(message);
}

// A random rigid camera: rotation about y then x, and a translation.
std::array<float, 12> random_camera(std::mt19937 &random) {
    std::uniform_real_distribution<float> angle(-3.14159f, 3.14159f), offset(-3000.f, 3000.f);
    const float yaw = angle(random), pitch = angle(random) * 0.25f;
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    return {cy, 0.f, -sy, offset(random), sy * sp, cp, cy * sp, offset(random) * 0.01f,
            sy * cp, -sp, cy * cp, offset(random)};
}

void check(const Rules &rules) {
    std::mt19937 random(1006);
    std::uniform_real_distribution<float> where(-3000.f, 3000.f), across(-23.f, 23.f),
        height(-50.f, 150.f), unit(0.f, 1.f);
    constexpr float kMovableLength = 2.f;
    unsigned edges = 0, tessellated = 0;
    for (int trial = 0; trial < 200000; ++trial) {
        // Patch A = (shared0, shared1, third_a), patch B = (shared1, shared0, third_b):
        // the shared edge in opposite corner orders, as neighbouring patches have it.
        const Vec3 shared0{where(random), height(random), where(random)};
        const Vec3 shared1 = shared0 + Vec3{across(random), across(random) * 0.1f, across(random)};
        const Vec3 third_a = shared0 + Vec3{across(random), 0.f, across(random)};
        const Vec3 third_b = shared0 + Vec3{across(random), 0.f, across(random)};
        // The camera is near the edge in most trials, so factors above 1 are tested.
        auto rows = random_camera(random);
        const Vec3 near_camera = shared0 + Vec3{across(random) * 4.f, 2.f, across(random) * 4.f};
        const Vec3 moved = camera_space(rows, near_camera);
        if (trial % 4 != 0)
            for (int r = 0; r < 3; ++r)
                rows[4 * r + 3] -= moved[r];
        const float factor_a = visible_factor(rules, rows, shared0, shared1);
        const float factor_b = visible_factor(rules, rows, shared1, shared0);
        require(same_bits(factor_a, factor_b), "visible pass: shared edge factors differ");
        const Vec3 eye = near_camera;
        require(same_bits(shadow_factor(rules, eye, shared0, shared1),
                          shadow_factor(rules, eye, shared1, shared0)),
                "shadow pass: shared edge factors differ");
        if (factor_a > 1.f)
            ++tessellated;
        ++edges;

        // Points along the shared edge: identical position and move weight.
        const Vec3 up{0.f, 1.f, 0.f};
        const auto normal = [&](bool movable) { return movable ? up * kMovableLength : up; };
        const bool move0 = unit(random) < 0.5f, move1 = unit(random) < 0.5f;
        const std::array<Vec3, 3> corners_a{shared0, shared1, third_a};
        const std::array<Vec3, 3> corners_b{shared1, shared0, third_b};
        const std::array<Vec3, 3> normals_a{normal(move0), normal(move1),
                                            normal(unit(random) < 0.5f)};
        const std::array<Vec3, 3> normals_b{normal(move1), normal(move0),
                                            normal(unit(random) < 0.5f)};
        // A tessellator weight and its exact complement (fixed-point domain
        // coordinates make 1 - t exact), as both patches receive them.
        const float t = std::ldexp(std::floor(unit(random) * 65536.f), -16);
        const std::array<float, 3> weights_a{1.f - t, t, 0.f};
        const std::array<float, 3> weights_b{t, 1.f - t, 0.f};
        // Every corner order of both patches gives the same point and weight.
        const Vec3 point = interpolate(corners_a, corners_a, weights_a);
        const float weight = move_weight(rules, normals_a, weights_a);
        for (int order = 0; order < 6; ++order) {
            for (int side = 0; side < 2; ++side) {
                const auto &corners = side == 0 ? corners_a : corners_b;
                const auto &normals = side == 0 ? normals_a : normals_b;
                const auto &weights = side == 0 ? weights_a : weights_b;
                const auto ordered = reorder(corners, order);
                const auto ordered_weights = reorder(weights, order);
                require(same_bits(interpolate(ordered, ordered, ordered_weights), point),
                        "shared edge point positions differ");
                require(same_bits(interpolate(ordered, reorder(normals, order), ordered_weights),
                                  interpolate(corners_a, normals_a, weights_a)),
                        "shared edge normals differ");
                require(same_bits(move_weight(rules, reorder(normals, order), ordered_weights),
                                  weight),
                        "shared edge move weights differ");
            }
        }
        if (!move0 && !move1)
            require(move_weight(rules, normals_a, weights_a) == 0.f,
                    "an edge whose corners stay moved");
    }
    require(tessellated > edges / 4, "too few trials were tessellated to test anything");
    std::printf("Ground tessellation checks: %u shared edges (%u tessellated) identical\n", edges,
                tessellated);
}

} // namespace

int main(int argc, char **argv) {
    try {
        if (argc != 2)
            throw std::runtime_error("usage: ground_tessellation_checks <ground_tessellation.glsl>");
        check(read_rules(argv[1]));
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "Ground tessellation checks: %s\n", error.what());
        return 1;
    }
}
