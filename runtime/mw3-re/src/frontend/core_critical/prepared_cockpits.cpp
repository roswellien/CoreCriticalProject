#include "prepared_cockpits.hpp"
#include "prepared_model_nodes.hpp"
#include "prepared_models.hpp"

#include "frontend/sdl/log.h"
#include "gamez/zclass/cls_node.h"
#include "platform/prepared_pack_visuals.h"
#include "renderer/donor_retarget.hpp"

#include "../../../third_party/nlohmann-json/json.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace cc_mw3_re {
namespace {
namespace math = mw34::donor;
using ::platform::prepared::Matrix;
using ::platform::prepared::PackVisualError;

// Where each damage decal sits on the glass, in decal sizes along the
// eye-facing right and up axes: three crack slots, then three ding slots.
// Fixed and spread out so several hits don't stack on one spot.
constexpr std::array<std::array<double, 2>, 6> kDecalSlotOffsets{{
    {-0.55, 0.30}, {0.50, 0.20}, {0.00, -0.40}, {0.45, -0.30}, {-0.45, -0.25}, {0.10, 0.45}}};

// One unit quad shared by every decal, centred on the origin in z = 0 and
// facing +z, UV 0..1. Its address never changes, as the GPU geometry cache
// (keyed by batch address) needs.
const ::platform::prepared::Batch &decal_quad() {
    static const ::platform::prepared::Batch quad = [] {
        ::platform::prepared::Batch batch;
        batch.owner = batch.visibility = "cockpit-decal";
        const auto corner = [](float x, float y) {
            return ::platform::prepared::Vertex{x - 0.5f, y - 0.5f, 0, 0, 0, 1, x, 1 - y};
        };
        batch.vertices = {corner(0, 0), corner(1, 0), corner(1, 1),
                          corner(0, 0), corner(1, 1), corner(0, 1)};
        return batch;
    }();
    return quad;
}

math::Vec cross(const math::Vec &a, const math::Vec &b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
double dot(const math::Vec &a, const math::Vec &b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// The eye-facing frame the decals are laid out in, in cockpit-root space.
struct DecalFrame {
    math::Vec centre, normal, right, up;
    double extent{}; // the glass's smaller extent across the eye's view
};

// Nothing when the eye sits on the glass centroid or the glass has no extent
// across the eye's view (seen edge-on): the decal basis would be undefined.
std::optional<DecalFrame> decal_frame(const PreparedCockpits::Cockpit &cockpit,
                                      const Matrix &root_camera) {
    const auto eye = math::point(math::inverse(root_camera), {0, 0, 0});
    const math::Vec centroid{cockpit.glass_centroid[0], cockpit.glass_centroid[1],
                             cockpit.glass_centroid[2]};
    const math::Vec toward_eye{eye[0] - centroid[0], eye[1] - centroid[1], eye[2] - centroid[2]};
    const double distance = std::sqrt(dot(toward_eye, toward_eye));
    if (!(distance > 1e-5))
        return std::nullopt;
    DecalFrame frame;
    frame.centre = centroid;
    frame.normal = {toward_eye[0] / distance, toward_eye[1] / distance, toward_eye[2] / distance};
    // Root +y is up unless the eye looks along it (within 10 degrees).
    const double cos_10_degrees = 0.98480775301220806;
    const math::Vec up_reference = std::abs(frame.normal[1]) > cos_10_degrees
                                       ? math::Vec{0, 0, 1}
                                       : math::Vec{0, 1, 0};
    frame.right = math::unit(cross(up_reference, frame.normal));
    frame.up = cross(frame.normal, frame.right);
    // The glass's extent across the eye's view: its vertices projected on the
    // decal's right and up axes (owner decision on the decal size).
    double low_right = 0, high_right = 0, low_up = 0, high_up = 0;
    for (const auto &vertex : cockpit.glass_vertices) {
        const math::Vec offset{vertex[0] - centroid[0], vertex[1] - centroid[1],
                               vertex[2] - centroid[2]};
        const double along_right = dot(offset, frame.right), along_up = dot(offset, frame.up);
        low_right = std::min(low_right, along_right);
        high_right = std::max(high_right, along_right);
        low_up = std::min(low_up, along_up);
        high_up = std::max(high_up, along_up);
    }
    frame.extent = std::min(high_right - low_right, high_up - low_up);
    if (!(kDingDecalFraction * frame.extent > 1e-4))
        return std::nullopt;
    return frame;
}

// Slots 0-2 are cracks, 3-5 dings.
bool crack_slot(unsigned slot) {
    return slot < 3;
}

// The decal quad's model matrix in cockpit-root space: scaled to the decal
// size, lifted toward the eye off the glass, and moved to its slot.
Matrix decal_matrix(const DecalFrame &frame, unsigned slot) {
    const double size =
        (crack_slot(slot) ? kCrackDecalFraction : kDingDecalFraction) * frame.extent;
    const double lift = 0.02 * size + 0.002;
    const double placement = kDecalPlacementFraction * frame.extent;
    const auto &offset = kDecalSlotOffsets[slot];
    math::Vec centre;
    for (unsigned axis = 0; axis < 3; ++axis)
        centre[axis] = frame.centre[axis] + frame.normal[axis] * lift +
                       (frame.right[axis] * offset[0] + frame.up[axis] * offset[1]) * placement;
    return {frame.right[0] * size, frame.up[0] * size, frame.normal[0], centre[0],
            frame.right[1] * size, frame.up[1] * size, frame.normal[1], centre[1],
            frame.right[2] * size, frame.up[2] * size, frame.normal[2], centre[2],
            0,                     0,                  0,                1};
}

bool finite(const Matrix &matrix) {
    return std::all_of(matrix.begin(), matrix.end(), [](double value) { return std::isfinite(value); });
}

[[noreturn]] void marks_invalid(const std::string &why) {
    throw PackVisualError("cockpit-marks-invalid", why);
}

// cockpit-marks-v1's material names: 1 to 64 characters.
std::string marks_material(const nlohmann::json &value, const std::string &where) {
    if (!value.is_string())
        marks_invalid(where + " is not a material name");
    const auto name = value.get<std::string>();
    if (name.empty() || name.size() > 64)
        marks_invalid(where + " must be 1 to 64 characters");
    return name;
}

std::array<double, 3> position(const ::platform::prepared::Vertex &vertex) {
    return {vertex[0], vertex[1], vertex[2]};
}

// The name of the HD material batch `index` is drawn with (contract 4: a
// batch's material is its bound BWTEX1 image's name).
const std::string &batch_material(const PreparedCockpits::Cockpit &cockpit, std::size_t index) {
    return cockpit.textures.images.at(cockpit.textures.bindings.at(index)).name;
}

// Splits the batches into the draw lists and checks that every marked material
// is in the mesh. A screen material wins over glass (both are allowed by the
// schema; the screen is the more specific mark).
void resolve_marks(PreparedCockpits::Cockpit &cockpit, const CockpitMarks &marks) {
    // The schema makes slots unique, not materials. A material marked for two
    // slots can show only one picture, so it keeps the first slot it is listed
    // for; the binding still loads, with one warning.
    std::map<std::string, unsigned> screen_slots;
    for (const auto &[slot, material] : marks.screens) {
        const auto [kept, inserted] = screen_slots.emplace(material, slot);
        if (!inserted)
            sdlfe::log::line(sdlfe::log::Level::warn,
                             "cockpit-screen-slot-repeated: Pack visuals %s: %s cockpit marks "
                             "material `%s` for screen slots %u and %u; the cockpit loads and "
                             "keeps slot %u\n",
                             cockpit.pack.c_str(), cockpit.model.c_str(), material.c_str(),
                             kept->second, slot, kept->second);
    }
    const std::set<std::string> glass(marks.glass.begin(), marks.glass.end());
    const std::map<std::string, DamagePiece> damage(marks.damage.begin(), marks.damage.end());
    std::set<std::string> found;
    for (std::size_t index = 0; index < cockpit.mesh.batches.size(); ++index) {
        const auto &material = batch_material(cockpit, index);
        found.insert(material);
        // read_cockpit_marks keeps damage materials apart from glass and screens.
        if (const auto piece = damage.find(material); piece != damage.end())
            cockpit.damage.emplace_back(piece->second, index);
        else if (const auto screen = screen_slots.find(material); screen != screen_slots.end())
            cockpit.screens.emplace_back(screen->second, index);
        else if (glass.count(material))
            cockpit.glass.push_back(index);
        else
            cockpit.opaque.push_back(index);
    }
    for (const auto &name : marks.glass)
        if (!found.count(name))
            marks_invalid("marks material `" + name + "` is not in the mesh");
    for (const auto &[slot, name] : marks.screens)
        if (!found.count(name))
            marks_invalid("marks material `" + name + "` is not in the mesh");
    for (const auto &[name, piece] : marks.damage)
        if (!found.count(name))
            marks_invalid("marks material `" + name + "` is not in the mesh");
}

// The decals are centred on the glass: the area-weighted centroid of its
// triangles, or the plain vertex mean when the glass has no area.
void measure_glass(PreparedCockpits::Cockpit &cockpit) {
    std::array<double, 3> weighted{}, mean{};
    double total_area = 0;
    for (const auto index : cockpit.glass) {
        const auto &vertices = cockpit.mesh.batches[index].vertices;
        for (std::size_t first = 0; first + 2 < vertices.size(); first += 3) {
            const auto a = position(vertices[first]);
            const auto b = position(vertices[first + 1]);
            const auto c = position(vertices[first + 2]);
            const std::array<double, 3> ab{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
            const std::array<double, 3> ac{c[0] - a[0], c[1] - a[1], c[2] - a[2]};
            const std::array<double, 3> cross{ab[1] * ac[2] - ab[2] * ac[1],
                                              ab[2] * ac[0] - ab[0] * ac[2],
                                              ab[0] * ac[1] - ab[1] * ac[0]};
            const double area =
                0.5 * std::sqrt(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
            for (unsigned axis = 0; axis < 3; ++axis)
                weighted[axis] += area * (a[axis] + b[axis] + c[axis]) / 3;
            total_area += area;
        }
        for (const auto &vertex : vertices) {
            cockpit.glass_vertices.push_back(position(vertex));
            for (unsigned axis = 0; axis < 3; ++axis)
                mean[axis] += vertex[axis];
        }
    }
    if (total_area > 0) {
        for (unsigned axis = 0; axis < 3; ++axis)
            cockpit.glass_centroid[axis] = weighted[axis] / total_area;
    } else if (!cockpit.glass_vertices.empty()) {
        for (unsigned axis = 0; axis < 3; ++axis)
            cockpit.glass_centroid[axis] = mean[axis] / double(cockpit.glass_vertices.size());
    }
}

std::string read_all(std::istream &input) {
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

PreparedCockpits::Cockpit
load_cockpit(const sdlfe::PreparedCockpitBinding &binding,
             const std::shared_ptr<::mw34::materials::SurfaceDecodedBudget> &budget) {
    if (!binding.pack_source || !binding.pack_source->files)
        throw std::runtime_error("cockpit binding has no pack files");
    const auto &files = *binding.pack_source->files;
    PreparedCockpits::Cockpit cockpit;
    cockpit.model = binding.model;
    cockpit.pack = binding.pack_source->pack;

    auto mesh_payload = ::platform::prepared::read_pack_payload(files, binding.mesh);
    auto &mesh_input = *mesh_payload.input;
    // Refuse the two mesh versions a cockpit can't use before decoding them;
    // read_mesh would accept both. Then rewind so read_mesh sees the magic again.
    char magic[8]{};
    mesh_input.read(magic, sizeof magic);
    if (mesh_input.gcount() == std::streamsize(sizeof magic) &&
        std::string_view(magic, 6) == "BWMESH" && !magic[7]) {
        if (magic[6] == '4')
            throw PackVisualError("cockpit-mesh-version", "BWMESH4 is skinned");
        if (magic[6] == '7')
            throw PackVisualError("cockpit-mesh-version",
                                  "BWMESH7 needs the Orion hip-guard batches");
    }
    mesh_input.clear();
    mesh_input.seekg(0);
    cockpit.mesh = ::platform::prepared::read_mesh(mesh_input);
    if (!cockpit_mesh_version_accepted(cockpit.mesh.version))
        throw PackVisualError("cockpit-mesh-version", "BWMESH" +
                                                          std::to_string(cockpit.mesh.version) +
                                                          " is not a cockpit mesh version");
    auto textures_payload = ::platform::prepared::read_pack_payload(files, binding.textures);
    cockpit.textures = ::platform::prepared::read_textures(*textures_payload.input);
    ::platform::prepared::validate_bindings(cockpit.mesh, cockpit.textures);

    const auto marks_file = files.files.find(binding.marks);
    if (marks_file == files.files.end())
        throw PackVisualError("visual-file-undeclared", "Schema 3 payload was not admitted");
    if (marks_file->second > kCockpitMarksMaxBytes)
        marks_invalid("the marks file is over " + std::to_string(kCockpitMarksMaxBytes) +
                      " bytes");
    auto marks_payload = ::platform::prepared::read_pack_payload(files, binding.marks);
    resolve_marks(cockpit, read_cockpit_marks(read_all(*marks_payload.input)));
    for (const auto &[slot, index] : cockpit.screens) {
        if (slot >= 3) // Only slots 0-2 can show a stock animation's frame.
            continue;
        auto flipped = cockpit.mesh.batches[index];
        for (auto &vertex : flipped.vertices)
            vertex[7] = 1.f - vertex[7];
        cockpit.native_screen_batches.emplace(index, std::move(flipped));
    }

    if (binding.normals) {
        auto normals_payload = ::platform::prepared::read_pack_payload(files, *binding.normals);
        cockpit.normals =
            ::platform::prepared::read_normals(*normals_payload.input, cockpit.textures);
    }
    if (binding.materials) {
        auto materials_payload =
            ::platform::prepared::read_pack_payload(files, *binding.materials);
        auto loaded = load_surface_materials(
            cockpit.mesh, cockpit.textures, cockpit.normals, *materials_payload.input,
            materials_payload.bytes, binding.model + ":cockpit", mesh_payload.sha256,
            materials_payload.sha256, budget);
        cockpit.surface_materials = std::move(loaded.pack);
        cockpit.height_bindings = std::move(loaded.height_bindings);
    }
    // As for models, a bound albedo supplies the final material colour.
    for (auto &batch : cockpit.mesh.batches)
        batch.color = 0xffffffff;
    measure_glass(cockpit);
    return cockpit;
}

} // namespace

CockpitMarks read_cockpit_marks(const std::string &text) {
    if (text.compare(0, 3, "\xef\xbb\xbf") == 0)
        marks_invalid("the marks file starts with a UTF-8 byte order mark");
    nlohmann::json document;
    bool duplicate_key = false;
    try {
        std::vector<std::set<std::string>> keys;
        document = nlohmann::json::parse(
            text, [&](int depth, nlohmann::json::parse_event_t event, nlohmann::json &value) {
                if (depth > 64)
                    throw std::runtime_error("the marks nest more than 64 levels deep");
                if (event == nlohmann::json::parse_event_t::object_start)
                    keys.emplace_back();
                if (event == nlohmann::json::parse_event_t::key &&
                    !keys.back().insert(value.get<std::string>()).second)
                    duplicate_key = true;
                if (event == nlohmann::json::parse_event_t::object_end)
                    keys.pop_back();
                return true;
            });
    } catch (const std::exception &error) {
        marks_invalid(std::string("the marks are not valid JSON: ") + error.what());
    }
    if (duplicate_key)
        marks_invalid("the marks repeat a key");
    if (!document.is_object())
        marks_invalid("the marks are not a JSON object");
    for (const auto &[key, value] : document.items())
        if (key != "version" && key != "glass" && key != "screens" && key != "damage")
            marks_invalid("unknown marks key `" + key + "`");
    const auto version = document.find("version");
    if (version == document.end() || !version->is_number_integer() || *version != 1)
        marks_invalid("`version` must be 1");
    const auto glass = document.find("glass");
    if (glass == document.end() || !glass->is_array() || glass->empty() || glass->size() > 64)
        marks_invalid("`glass` must list 1 to 64 materials");
    CockpitMarks marks;
    std::set<std::string> glass_names;
    for (const auto &entry : *glass) {
        auto name = marks_material(entry, "a `glass` entry");
        if (!glass_names.insert(name).second)
            marks_invalid("`glass` lists `" + name + "` twice");
        marks.glass.push_back(std::move(name));
    }
    if (const auto screens = document.find("screens"); screens != document.end()) {
        if (!screens->is_array() || screens->size() > 16)
            marks_invalid("`screens` must list at most 16 slots");
        std::set<unsigned> slots;
        for (const auto &screen : *screens) {
            if (!screen.is_object() || screen.size() != 2 || !screen.contains("slot") ||
                !screen.contains("material"))
                marks_invalid("a screen must have exactly `slot` and `material`");
            const auto &slot = screen.at("slot");
            if (!slot.is_number_integer() || slot.get<std::int64_t>() < 0 ||
                slot.get<std::int64_t>() > 15)
                marks_invalid("a screen `slot` must be an integer from 0 to 15");
            const auto number = unsigned(slot.get<std::int64_t>());
            if (!slots.insert(number).second)
                marks_invalid("screen slot " + std::to_string(number) + " appears more than once");
            marks.screens.emplace_back(number, marks_material(screen.at("material"),
                                                              "a screen `material`"));
        }
    }
    if (const auto damage = document.find("damage"); damage != document.end()) {
        if (!damage->is_array() || damage->size() > 64)
            marks_invalid("`damage` must list at most 64 materials");
        std::set<std::string> screen_names;
        for (const auto &[slot, name] : marks.screens)
            screen_names.insert(name);
        std::set<std::string> damage_names;
        for (const auto &entry : *damage) {
            if (!entry.is_object() || entry.size() != 2 || !entry.contains("material") ||
                !entry.contains("piece"))
                marks_invalid("a damage entry must have exactly `material` and `piece`");
            auto name = marks_material(entry.at("material"), "a damage `material`");
            const auto &piece_name = entry.at("piece");
            const auto piece =
                piece_name.is_string() ? damage_piece(piece_name.get<std::string>()) : std::nullopt;
            if (!piece)
                marks_invalid("damage material `" + name +
                              "` names no known piece (crack01..03, ding01..03, hcrack01..03)");
            if (!damage_names.insert(name).second)
                marks_invalid("`damage` lists `" + name + "` twice");
            if (glass_names.count(name) || screen_names.count(name))
                marks_invalid("damage material `" + name + "` is also marked as glass or a screen");
            marks.damage.emplace_back(std::move(name), *piece);
        }
    }
    return marks;
}

std::optional<DamagePiece> damage_piece(const std::string &name) {
    static const std::map<std::string, DamagePiece> pieces{
        {"crack01", DamagePiece::crack01},   {"crack02", DamagePiece::crack02},
        {"crack03", DamagePiece::crack03},   {"ding01", DamagePiece::ding01},
        {"ding02", DamagePiece::ding02},     {"ding03", DamagePiece::ding03},
        {"hcrack01", DamagePiece::hcrack01}, {"hcrack02", DamagePiece::hcrack02},
        {"hcrack03", DamagePiece::hcrack03}};
    const auto found = pieces.find(name);
    if (found == pieces.end())
        return std::nullopt;
    return found->second;
}

std::string damage_library_name(const std::string &texture_name) {
    return texture_name.substr(0, texture_name.find('@'));
}

bool damage_piece_shown(DamagePiece piece, const ::platform::CockpitLiveState &live) {
    const auto index = unsigned(piece);
    if (index < 3)
        return live.cracks[index];
    if (index < 6)
        return live.dings[index - 3];
    return live.hcracks[index - 6];
}

float decal_edge_fade(float u, float v) {
    // 0 at the centre, 1 at the middle of an edge, about 1.41 in a corner.
    const float radius = 2.f * std::sqrt((u - .5f) * (u - .5f) + (v - .5f) * (v - .5f));
    constexpr float fade_start = .5f, fade_end = .9f;
    const float t = std::clamp((radius - fade_start) / (fade_end - fade_start), 0.f, 1.f);
    return 1.f - t * t * (3.f - 2.f * t);
}

float decal_corner_fade(float u, float v, float impact_u, float impact_v) {
    // 0 at the impact corner, 1 along the far end of its two edges.
    const float distance =
        std::sqrt((u - impact_u) * (u - impact_u) + (v - impact_v) * (v - impact_v));
    constexpr float fade_start = .65f, fade_end = 1.f;
    const float t = std::clamp((distance - fade_start) / (fade_end - fade_start), 0.f, 1.f);
    return 1.f - t * t * (3.f - 2.f * t);
}

namespace {

// One output texel's taps along one axis: the source texels it covers (an
// area average, when the picture shrinks) or the two bilinear taps around it
// (clamped edges, as the stock decal's clamped addressing samples it). At most
// `count` taps; a shrink of more than kMaxTaps to one is refused up front.
struct AxisTaps {
    static constexpr unsigned kMaxTaps = 64;
    unsigned first = 0, count = 0;
    float weights[kMaxTaps]{};
};

std::vector<AxisTaps> axis_taps(unsigned out_size, unsigned in_size) {
    std::vector<AxisTaps> result(out_size);
    const float ratio = float(in_size) / float(out_size);
    const bool shrink = in_size > out_size;
    for (unsigned out = 0; out < out_size; ++out) {
        auto &taps = result[out];
        if (shrink) {
            const unsigned first = unsigned(std::floor(out * ratio));
            const unsigned last = std::min(in_size, unsigned(std::ceil((out + 1) * ratio)));
            if (last - first > AxisTaps::kMaxTaps)
                throw std::runtime_error("Cockpit picture shrinks too far");
            taps.first = first;
            taps.count = last - first;
            for (unsigned k = 0; k < taps.count; ++k)
                taps.weights[k] = 1.f;
            continue;
        }
        const float position = std::clamp((out + .5f) * ratio - .5f, 0.f, float(in_size - 1));
        const unsigned low = unsigned(position);
        const float along = position - float(low);
        taps.first = low;
        taps.count = low + 1 < in_size ? 2 : 1;
        taps.weights[0] = 1 - along;
        taps.weights[1] = along;
        if (taps.count == 1)
            taps.weights[0] = 1;
    }
    return result;
}

// The picture resampled to out_w x out_h, RGBA as floats (alpha 0..255). Colour
// is weighted by alpha so the colour hidden under transparent texels does not
// bleed in as a fringe.
std::vector<std::array<float, 4>> resample_picture(const std::vector<std::uint32_t> &pixels,
                                                   unsigned width, unsigned height,
                                                   unsigned out_w, unsigned out_h) {
    const auto columns = axis_taps(out_w, width);
    const auto rows = axis_taps(out_h, height);
    std::vector<std::array<float, 4>> resampled(std::size_t(out_w) * out_h);
    for (unsigned y = 0; y < out_h; ++y) {
        const auto &row = rows[y];
        for (unsigned x = 0; x < out_w; ++x) {
            const auto &column = columns[x];
            float alpha = 0, weight = 0;
            std::array<float, 3> weighted{}, plain{};
            for (unsigned j = 0; j < row.count; ++j)
                for (unsigned i = 0; i < column.count; ++i) {
                    const auto pixel =
                        pixels[std::size_t(row.first + j) * width + column.first + i];
                    const float tap = row.weights[j] * column.weights[i];
                    const float texel_alpha = float(pixel >> 24) * tap;
                    alpha += texel_alpha;
                    weight += tap;
                    for (unsigned c = 0; c < 3; ++c) {
                        const float value = float((pixel >> (8 * c)) & 255U);
                        weighted[c] += value * texel_alpha;
                        plain[c] += value * tap;
                    }
                }
            auto &out = resampled[std::size_t(y) * out_w + x];
            for (unsigned c = 0; c < 3; ++c)
                out[c] = alpha > 0 ? weighted[c] / alpha : plain[c] / weight;
            out[3] = alpha / weight;
        }
    }
    return resampled;
}

std::uint32_t pack_rgba(const std::array<float, 4> &colour, float alpha) {
    const auto byte = [](float value) {
        return std::uint32_t(std::lround(std::clamp(value, 0.f, 255.f)));
    };
    return byte(colour[0]) | byte(colour[1]) << 8 | byte(colour[2]) << 16 | byte(alpha) << 24;
}

} // namespace

DecalImage fit_picture(const std::vector<std::uint32_t> &pixels, unsigned width, unsigned height,
                       unsigned max_size) {
    if (width == 0 || height == 0 || pixels.size() != std::size_t(width) * height)
        throw std::runtime_error("Cockpit picture has no pixels");
    DecalImage image;
    image.width = std::min(width, max_size);
    image.height = std::min(height, max_size);
    if (image.width == width && image.height == height) {
        image.pixels = pixels;
        return image;
    }
    const auto resampled = resample_picture(pixels, width, height, image.width, image.height);
    image.pixels.resize(resampled.size());
    for (std::size_t index = 0; index < resampled.size(); ++index)
        image.pixels[index] = pack_rgba(resampled[index], resampled[index][3]);
    return image;
}

DecalImage make_decal_image(const std::vector<std::uint32_t> &pixels, unsigned width,
                            unsigned height, DecalLayout layout) {
    if (width == 0 || height == 0 || pixels.size() != std::size_t(width) * height)
        throw std::runtime_error("Cockpit decal picture has no pixels");
    // A quarter crack's impact corner: the one holding the most alpha.
    bool impact_left = false, impact_top = false;
    if (layout == DecalLayout::quarter) {
        const unsigned box_w = std::max(1U, width / 8), box_h = std::max(1U, height / 8);
        const auto corner_alpha = [&](bool left, bool top) {
            double sum = 0;
            for (unsigned y = 0; y < box_h; ++y)
                for (unsigned x = 0; x < box_w; ++x) {
                    const unsigned sx = left ? x : width - 1 - x, sy = top ? y : height - 1 - y;
                    sum += double(pixels[std::size_t(sy) * width + sx] >> 24);
                }
            return sum;
        };
        double best = -1;
        for (const bool left : {false, true})
            for (const bool top : {false, true})
                if (const double sum = corner_alpha(left, top); sum > best) {
                    best = sum;
                    impact_left = left;
                    impact_top = top;
                }
    }
    DecalImage image;
    image.width = std::clamp(width, kDecalImageMinSize, kDecalImageMaxSize);
    image.height = std::clamp(height, kDecalImageMinSize, kDecalImageMaxSize);
    const std::size_t count = std::size_t(image.width) * image.height;
    const auto resampled = resample_picture(pixels, width, height, image.width, image.height);
    // When a small picture is enlarged, a box blur of the alpha, half a
    // source texel wide each way, rounds the one-bit staircase bilinear
    // filtering alone leaves. A picture as large as the copy is not blurred.
    const int radius_x = image.width > width ? std::max(1, int(image.width / width / 2)) : 0;
    const int radius_y = image.height > height ? std::max(1, int(image.height / height / 2)) : 0;
    const int w = int(image.width), h = int(image.height);
    std::vector<float> alpha(count);
    for (std::size_t index = 0; index < count; ++index)
        alpha[index] = resampled[index][3];
    if (radius_x > 0) {
        std::vector<float> across(count);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float sum = 0;
                for (int k = -radius_x; k <= radius_x; ++k)
                    sum += alpha[std::size_t(y) * w + std::clamp(x + k, 0, w - 1)];
                across[std::size_t(y) * w + x] = sum / float(2 * radius_x + 1);
            }
        alpha.swap(across);
    }
    if (radius_y > 0) {
        std::vector<float> down(count);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float sum = 0;
                for (int k = -radius_y; k <= radius_y; ++k)
                    sum += alpha[std::size_t(std::clamp(y + k, 0, h - 1)) * w + x];
                down[std::size_t(y) * w + x] = sum / float(2 * radius_y + 1);
            }
        alpha.swap(down);
    }
    image.pixels.resize(count);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const std::size_t index = std::size_t(y) * w + x;
            const float u = (x + .5f) / float(w), v = (y + .5f) / float(h);
            const float fade = layout == DecalLayout::quarter
                                   ? decal_corner_fade(u, v, impact_left ? 0.f : 1.f,
                                                       impact_top ? 0.f : 1.f)
                                   : decal_edge_fade(u, v);
            image.pixels[index] = pack_rgba(resampled[index], alpha[index] * fade);
        }
    return image;
}

std::optional<CockpitOwner> cockpit_owner(const zcls::Node *cockpit_root) {
    // A cockpit root is the tree mech3::hud_model loaded for a mech (its own
    // _hud.flt or a borrowed stock cockpit), hung directly on the mech's torso
    // by Torso::set_cockpit. The load flag is what identifies it: a distance-LOD
    // tree (mech_<chassis>_1.flt) hung under the mech root by lod_switch is
    // also a library root under another asset of the same mech.
    if (!cockpit_root || !cockpit_root->loaded_as_cockpit || !cockpit_root->source_asset_root ||
        !cockpit_root->source_asset)
        return std::nullopt;
    if (cockpit_root->parent_count() != 1 || !cockpit_root->parents || !cockpit_root->parents[0])
        return std::nullopt;
    const zcls::Node *torso = cockpit_root->parents[0];
    if (!torso->source_asset || torso->source_asset == cockpit_root->source_asset)
        return std::nullopt;
    const zcls::Node *mech_root = prepared_nodes::source_root(torso);
    if (!mech_root || !mech_root->source_asset)
        return std::nullopt;
    const auto key = prepared_nodes::mech_asset_key(mech_root->source_asset->name);
    if (!key)
        return std::nullopt;
    return CockpitOwner{std::string(key->chassis), mech_root};
}

PreparedFiles prepared_files(std::vector<std::string> paths,
                             const ::platform::prepared::PackModelSource *source) {
    PreparedFiles files;
    if (source) {
        files.pack = source->pack;
        if (source->files)
            files.sizes = source->files->files;
    }
    for (const auto &path : paths) {
        // A file that is missing keeps the default time; loading it says what is wrong.
        std::error_code missing;
        const auto time = std::filesystem::last_write_time(std::filesystem::u8path(path), missing);
        files.written.push_back(missing ? std::filesystem::file_time_type{} : time);
    }
    files.paths = std::move(paths);
    return files;
}

PreparedCockpits::PreparedCockpits(
    const std::vector<sdlfe::PreparedCockpitBinding> &bindings,
    const std::shared_ptr<::mw34::materials::SurfaceDecodedBudget> &budget) {
    select(bindings, budget);
}

void PreparedCockpits::select(
    const std::vector<sdlfe::PreparedCockpitBinding> &bindings,
    const std::shared_ptr<::mw34::materials::SurfaceDecodedBudget> &budget) {
    std::move(cockpits_.begin(), cockpits_.end(), std::back_inserter(unselected_));
    cockpits_.clear();
    // Growing would copy the cockpits already chosen, and so change their addresses.
    cockpits_.reserve(bindings.size());
    for (const auto &binding : bindings) {
        const auto pack = binding.pack_source ? binding.pack_source->pack : std::string{};
        auto files = prepared_files({binding.mesh, binding.textures, binding.marks,
                                     binding.normals.value_or(""), binding.materials.value_or("")},
                                    binding.pack_source.get());
        const auto kept = std::find_if(
            unselected_.begin(), unselected_.end(), [&](const Cockpit &cockpit) {
                return cockpit.model == binding.model && cockpit.files == files;
            });
        if (kept != unselected_.end()) {
            cockpits_.push_back(std::move(*kept));
            unselected_.erase(kept);
            cockpits_.back().disabled = false;
            continue;
        }
        try {
            cockpits_.push_back(load_cockpit(binding, budget));
            cockpits_.back().files = std::move(files);
            const auto &loaded = cockpits_.back();
            MW3_LOG(I,
                    "Prepared cockpit loaded: %s from %s, BWMESH%u, %zu batches, %zu glass, "
                    "%zu screens, %zu damage\n",
                    loaded.model.c_str(), loaded.pack.c_str(), loaded.mesh.version,
                    loaded.mesh.batches.size(), loaded.glass.size(), loaded.screens.size(),
                    loaded.damage.size());
        } catch (const std::exception &error) {
            std::string code;
            if (const auto *problem = dynamic_cast<const PackVisualError *>(&error))
                code = problem->code + ": ";
            else if (dynamic_cast<const std::filesystem::filesystem_error *>(&error))
                code = "file-missing: ";
            sdlfe::log::line(sdlfe::log::Level::warn,
                             "cockpit-load-failed: Pack visuals %s: %s cockpit dropped: %s%s; "
                             "using native cockpit\n",
                             pack.c_str(), binding.model.c_str(), code.c_str(), error.what());
        }
    }
}

void PreparedCockpits::disable(const Cockpit &cockpit, const std::exception &error) const {
    if (cockpit.disabled)
        return;
    cockpit.disabled = true;
    // The same code as a load-time drop (contract 4 lists one cockpit code),
    // but worded so a pack author can tell a draw fault from a broken file.
    sdlfe::log::line(sdlfe::log::Level::warn,
                     "cockpit-load-failed: Pack visuals %s: %s cockpit disabled for session "
                     "after a draw fault: %s; using native cockpit\n",
                     cockpit.pack.c_str(), cockpit.model.c_str(), error.what());
}

std::vector<PreparedBatchDraw>
PreparedCockpits::draw(const Cockpit &cockpit, const ::platform::ModelDrawContext &context,
                       const ::platform::CockpitLiveState &live) const {
    try {
        const auto owner = cockpit_owner(static_cast<const zcls::Node *>(context.node));
        if (!owner || owner->model != cockpit.model)
            throw std::runtime_error("HD cockpit root is no longer under its mech");
        // The HD mesh is authored in torso-node space and the native root sits
        // at the torso origin (make_cockpit places it at 0,0,0), so the root's
        // pose is the mesh's pose; placement frames are ignored (contract 4).
        const auto camera = prepared_nodes::from_native(context.model_to_camera);
        const auto world = prepared_nodes::from_native(context.model_to_world);
        const auto identity = [&](std::size_t batch) {
            return PreparedDrawIdentity{true, reinterpret_cast<std::uintptr_t>(owner->mech_root),
                                        owner->mech_root->fixture_life, std::uint32_t(batch)};
        };
        const auto batch_draw = [&](std::size_t index, bool native_screen) {
            PreparedBatchDraw draw;
            draw.batch = &cockpit.mesh.batches[index];
            draw.texture = &cockpit.textures.images.at(cockpit.textures.bindings[index]);
            draw.camera = camera;
            draw.world = world;
            draw.identity = identity(index);
            // A native screen frame takes no HD normal map or surface material.
            if (native_screen)
                return draw;
            if (!cockpit.normals.bindings.empty() &&
                cockpit.normals.bindings[index] != ::platform::prepared::no_normal)
                draw.normal = &cockpit.normals.images.at(cockpit.normals.bindings[index]);
            if (index < cockpit.height_bindings.size())
                draw.height_binding = cockpit.height_bindings[index];
            const auto &materials = cockpit.surface_materials;
            if (materials && index < materials->bindings.size()) {
                const auto record = materials->bindings[index];
                if (record != ::mw34::materials::no_surface_material &&
                    record < materials->records.size())
                    draw.surface_material = materials->records[record].get();
            }
            return draw;
        };
        std::vector<PreparedBatchDraw> draws;
        for (const auto index : cockpit.opaque)
            draws.push_back(batch_draw(index, false));
        for (const auto &[slot, index] : cockpit.screens) {
            // Slots 0-2 show the stock screen animations; a slot whose animation
            // is missing, and every slot from 3, shows its own HD texture.
            const bool animated = slot < live.screen_textures.size() &&
                                  live.screen_textures[slot].handle >= 0;
            auto draw = batch_draw(index, animated);
            if (animated) {
                draw.batch = &cockpit.native_screen_batches.at(index);
                draw.native_texture = live.screen_textures[slot].handle;
                draw.native_address_u = live.screen_textures[slot].address_u;
                draw.native_address_v = live.screen_textures[slot].address_v;
                draw.temporal_animated_screen = true;
            }
            draws.push_back(std::move(draw));
        }
        for (const auto index : cockpit.glass) {
            auto draw = batch_draw(index, false);
            draw.opacity = kCockpitGlassOpacity;
            draw.tint_rgb = kCockpitGlassTint;
            draws.push_back(std::move(draw));
        }
        // Damage batches show exactly while their native piece would: unlit,
        // untinted, and with the library picture's alpha when there is one.
        for (const auto &[piece, index] : cockpit.damage) {
            if (!damage_piece_shown(piece, live))
                continue;
            auto draw = batch_draw(index, true);
            draw.unlit = true;
            draw.library_texture = &batch_material(cockpit, index);
            draws.push_back(std::move(draw));
        }
        if (!cockpit.damage.empty())
            return draws;
        // Without damage batches: one decal per active crack or ding slot with
        // a native picture.
        struct ActiveDecal {
            unsigned slot;
            ::platform::CockpitNativeTexture texture;
        };
        std::vector<ActiveDecal> active;
        bool missing_picture = false;
        for (unsigned slot = 0; slot < 3; ++slot) {
            if (live.cracks[slot]) {
                if (live.crack_textures[slot].handle >= 0)
                    active.push_back({slot, live.crack_textures[slot]});
                else
                    missing_picture = true;
            }
            if (live.dings[slot]) {
                if (live.ding_textures[slot].handle >= 0)
                    active.push_back({slot + 3, live.ding_textures[slot]});
                else
                    missing_picture = true;
            }
        }
        if (missing_picture && !cockpit.logged_missing_decal) {
            cockpit.logged_missing_decal = true;
            MW3_LOG(W, "Prepared cockpit %s: an active crack or ding has no native picture; "
                       "no decal for it\n",
                    cockpit.model.c_str());
        }
        if (!active.empty()) {
            const auto frame = cockpit.glass.empty() ? std::nullopt : decal_frame(cockpit, camera);
            std::vector<PreparedBatchDraw> decals;
            bool degenerate = !frame;
            for (const auto &decal : active) {
                if (degenerate)
                    break;
                const auto local = decal_matrix(*frame, decal.slot);
                PreparedBatchDraw draw;
                draw.batch = &decal_quad();
                draw.camera = math::product(camera, local);
                draw.world = math::product(world, local);
                if (!finite(local) || !finite(draw.camera) || !finite(draw.world)) {
                    degenerate = true;
                    break;
                }
                draw.native_texture = decal.texture.handle;
                draw.native_address_u = decal.texture.address_u;
                draw.native_address_v = decal.texture.address_v;
                draw.texture_alpha = true;
                draw.quarter_crack_decal = crack_slot(decal.slot);
                draw.unlit = true;
                draw.identity = identity(cockpit.mesh.batches.size() + decal.slot);
                decals.push_back(std::move(draw));
            }
            // A degenerate frame skips this frame's decals only; the rest of
            // the cockpit still draws and nothing is disabled.
            if (degenerate) {
                if (!cockpit.logged_decal_skip) {
                    cockpit.logged_decal_skip = true;
                    MW3_LOG(W, "Prepared cockpit %s: glass seen edge-on or from its centre; "
                               "damage decals skipped while it is\n",
                            cockpit.model.c_str());
                }
            } else {
                for (auto &decal : decals)
                    draws.push_back(std::move(decal));
            }
        }
        return draws;
    } catch (const std::exception &error) {
        disable(cockpit, error);
        return {};
    }
}

const PreparedCockpits::Cockpit *PreparedCockpits::binding_for(const zcls::Node *root) const {
    if (cockpits_.empty())
        return nullptr;
    const auto owner = cockpit_owner(root);
    if (!owner)
        return nullptr;
    const auto found = std::find_if(cockpits_.begin(), cockpits_.end(), [&](const auto &cockpit) {
        return cockpit.model == owner->model;
    });
    if (found == cockpits_.end() || found->disabled)
        return nullptr;
    // Own cockpits are named mech_<model>_hud.flt; a stock-share borrow can be
    // any mechlib tree. Say once which other trees are replaced, so a wrong
    // match under the torso shows in the log.
    const auto &name = root->source_asset->name;
    if (!std::string_view(name).ends_with("_hud.flt") && noted_root_names_.insert(name).second)
        MW3_LOG(I, "Prepared cockpit for %s replaces native tree %s (not a _hud.flt name)\n",
                found->model.c_str(), name.c_str());
    return &*found;
}

} // namespace cc_mw3_re
