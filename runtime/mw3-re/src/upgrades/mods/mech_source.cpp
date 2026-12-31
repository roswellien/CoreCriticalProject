#include "upgrades/mods/mech_source.h"
#include "upgrades/mods/mech_donor_export.h"
#include "mech3/patch_import.h"
#include <chrono>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <memory>
#include <nlohmann-json/json.hpp>
#include <numeric>
#include <set>
#include <sstream>

#include "frontend/core_critical/renderer/donor_retarget.hpp"
#include "gamez/zclass/cls_mechlib.h"
#include "gamez/zclass/camera.h"
#include "gamez/zclass/cls_mechlib_json.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/cls_util.h"
#include "gamez/zclass/cls_zbd.h"
#include "gamez/zclass/list.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zeffect/zeff_anim_json.h"
#include "gamez/zimage/zimg_library.h"
#include "gamez/zimage/zimg_texture.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_draw.h"
#include "gamez/zmodel/gmod_fog.h"
#include "gamez/zmodel/gmod_light.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zrender/zrndr_fog.h"
#include "gamez/zsiscript/si_script_json.h"
#include "gamez/zsound/zsnd.h"
#include "gamez/zutil/zutl_zar.h"
#include "gamez/zutil/zutl_zip.h"
#include "mech3/mech_anim.h"
#include "mech3/mech_config.h"
#include "mech3/mech_data.h"
#include "mech3/mech_names.h"
#include "mech3/mech_reader.h"
#include "mech3/mech_skin.h"
#include "mech3/mods.h"
#include "mech3/patch12.h"
#include "mech3/weapon.h"
#include "platform/prepared_model_emission.h"
#include "upgrades/mods/anim_defs.h"
#include "upgrades/mods/content_io.h"
#include "upgrades/mods/mech_stock_shares.h"
#include "upgrades/mods/model_library_data.h"
#include "upgrades/mods/named_overlays.h"
#include "upgrades/mods/pack_manifest.h"

namespace mech3 {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
thread_local std::vector<std::pair<std::string, std::string>> *dependency_sink = nullptr;
thread_local std::map<std::string, WeaponLab> *lab_values = nullptr;
thread_local std::set<fs::path> *opened_files = nullptr;
thread_local const std::chrono::steady_clock::time_point *collection_deadline = nullptr;
void require(bool value, const std::string &why) {
    if (!value)
        throw std::runtime_error(why);
}
void check_collection_time() {
    require(!collection_deadline || std::chrono::steady_clock::now() < *collection_deadline,
            "native inventory time limit");
}
struct CollectionTimeLease {
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    const std::chrono::steady_clock::time_point *saved = collection_deadline;
    CollectionTimeLease() { collection_deadline = &deadline; }
    ~CollectionTimeLease() { collection_deadline = saved; }
};
void reader_result(bool value, const std::string &label, const std::string &why) {
    require(value, label + why);
}
void shape(const Json &value, std::initializer_list<const char *> fields) {
    require(value.is_object() && value.size() == fields.size(), "unknown or missing recipe field");
    for (auto field : fields)
        require(value.contains(field), std::string("missing recipe field ") + field);
}
std::string identifier(const Json &value, size_t limit = 31) {
    require(value.is_string(), "identifier must be a string");
    const auto name = value.get<std::string>();
    require(!name.empty() && name.size() <= limit &&
                name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") ==
                    std::string::npos,
            "invalid identifier or expanded name exceeds native limit: " + name);
    return name;
}
std::string read(const fs::path &root, const std::string &path, size_t limit = 16 * 1024 * 1024) {
    check_collection_time();
    require(pack_relative_path_valid(path) && content_io::metadata_file(root, path),
            path + ": missing, unsafe, linked or non-regular own resource");
    std::string bytes, why;
    reader_result(content_io::read_text(root / fs::u8path(path), limit, &bytes, &why), path + ": ",
                  why);
    if (opened_files)
        opened_files->insert(fs::absolute(root / fs::u8path(path)).lexically_normal());
    return bytes;
}
Json document(const std::string &bytes) {
    std::vector<std::set<std::string>> keys;
    return Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json &value) {
        require(depth <= 64, "JSON nesting exceeds 64");
        if (event == Json::parse_event_t::object_start)
            keys.emplace_back();
        if (event == Json::parse_event_t::key)
            require(keys.back().insert(value.get<std::string>()).second, "duplicate JSON key");
        if (event == Json::parse_event_t::object_end)
            keys.pop_back();
        return true;
    });
}
Json digest_bytes(const std::string &path, const void *bytes, size_t size) {
    Sha256 hash;
    hash.add(static_cast<const uint8_t *>(bytes), size);
    return {{"path", path}, {"sha256", hash.hex()}, {"bytes", size}};
}
Json digest_file(const fs::path &file, const std::string &logical) {
    std::ifstream input(file, std::ios::binary);
    require(bool(input), "cannot hash " + logical);
    Sha256 hash;
    uint64_t size = 0;
    char buffer[65536];
    while (input) {
        check_collection_time();
        input.read(buffer, sizeof buffer);
        const auto count = static_cast<size_t>(input.gcount());
        size += count;
        require(size <= 9007199254740991ull, "input byte limit");
        hash.add(reinterpret_cast<const uint8_t *>(buffer), count);
    }
    require(!input.bad(), "cannot hash " + logical);
    return {{"path", logical}, {"sha256", hash.hex()}, {"bytes", size}};
}
struct ReaderLease {
    zrdr::State saved = std::move(zrdr::state());
    std::vector<mech3::ModWarning> notes = zrdr::swap_load_notes({});
    zrdr::LoadHook load_hook = zrdr::set_load_hook(nullptr);
    zrdr::MissingHook missing_hook = zrdr::set_missing_hook(nullptr);
    ReaderLease() { zrdr::state() = {}; zrdr::init(); }
    ~ReaderLease() {
        zrdr::shutdown(); zrdr::state() = std::move(saved);
        zrdr::swap_load_notes(std::move(notes));
        zrdr::set_load_hook(load_hook); zrdr::set_missing_hook(missing_hook);
    }
};
struct SoundLease {
    zsnd::State saved = std::move(zsnd::state());
    zsnd::Hooks hooks = zsnd::hooks();
    SoundLease() { zsnd::state() = {}; zsnd::hooks() = {}; }
    ~SoundLease() {
        zsnd::free_groups(nullptr);
        for (auto *set : zsnd::state().sets) delete set;
        zsnd::state() = std::move(saved);
        zsnd::hooks() = hooks;
    }
};
struct DefinitionIoLease {
    LoadSaved load = set_load_saved(nullptr);
    SaveAll save = set_save_all(nullptr);
    ~DefinitionIoLease() { set_load_saved(load); set_save_all(save); }
};
void sound_reader_shape(zrdr::Node *root) {
    int32_t syntax = 0;
    require(zrdr::get_int(root, "SYNTAX", &syntax) && syntax == 2,
            "unsupported or corrupt stock sound syntax");
    auto *sets = zrdr::find(root, "SETS");
    require(sets && sets->type == zrdr::List && sets->list[0].i % 2 == 1,
            "corrupt stock sound sets");
    for (int i = 1; i + 1 < sets->list[0].i; i += 2) {
        require(sets->list[i].type == zrdr::String && sets->list[i + 1].type == zrdr::List,
                "corrupt stock sound set pair");
        auto *set = &sets->list[i + 1];
        for (int j = 1; j < set->list[0].i; ++j) {
            auto *sound = &set->list[j];
            if (sound->type != zrdr::List) {
                require(sound->type == zrdr::String && j + 1 < set->list[0].i,
                        "corrupt stock sound set keyword");
                ++j;
                continue;
            }
            require(sound->list[0].i >= 3 && sound->list[1].type == zrdr::String && sound->list[2].type == zrdr::String,
                    "corrupt stock sound name or WAV path");
            require(pack_relative_path_valid(zutl::host(sound->list[2].s)), "unsafe stock WAV path");
            if (auto *range = zrdr::find(sound, "RANGE"))
                require(range->type == zrdr::List && range->list[0].i >= 3 &&
                            (range->list[1].type == zrdr::Int || range->list[1].type == zrdr::Float) &&
                            (range->list[2].type == zrdr::Int || range->list[2].type == zrdr::Float),
                        "corrupt stock sound RANGE");
            for (const char *key : {"QUEUE", "HIGH", "MED", "MEDIUM", "LOW"})
                if (auto *value = zrdr::find(sound, key))
                    require(value->type == zrdr::List && value->list[0].i >= 1,
                            std::string("corrupt stock sound ") + key);
        }
    }
    if (auto *groups = zrdr::find(root, "SOUND_GROUPS")) {
        require(groups->type == zrdr::List, "corrupt stock sound groups");
        for (int i = 1; i < groups->list[0].i; ++i)
            require(groups->list[i].type == zrdr::List && groups->list[i].list[0].i >= 2 &&
                        groups->list[i].list[1].type == zrdr::String,
                    "corrupt stock sound group");
    }
}
// Collection is synchronous and isolated. The saved pools stay owned by their
// caller; only the temporary native nodes allocated here are destroyed.
struct CollectionLease {
    zcls::NodePool nodes = std::move(zcls::nodes());
    zcls::Lists lists = std::move(zcls::lists());
    zmod::ModelPool models = std::move(zmod::models());
    zmod::MaterialTable materials = std::move(zmod::materials());
    std::unique_ptr<zimg::TextureTable> textures = std::make_unique<zimg::TextureTable>(zimg::textures());
    std::string world_path = zcls::zbd_path();
    zmod::ReadBound read_bound = zmod::read_bound();
    zcls::Frames frames = zcls::frames();
    std::unique_ptr<zcls::SceneWalk> scene_walk = std::make_unique<zcls::SceneWalk>(zcls::scene_walk());
    zcls::ListWalk list_walk = zcls::list_walk();
    zmod::LightList lights = zmod::light_list();
    zcls::OpenHook open_hook = zcls::open_hook();
    zmod::Fog model_fog = zmod::fog();
    zrndr::FogColor render_fog_color = zrndr::fog_color();
    zrndr::DeviceFog device_fog = zrndr::device_fog();
    CollectionLease() {
        zcls::nodes() = {}; zcls::lists() = {}; zmod::models() = {};
        zmod::materials() = {}; zimg::textures() = {};
        zcls::set_open_hook(nullptr);
        zmod::fog() = {};
        zrndr::fog_color() = {};
        zrndr::device_fog() = {};
        zmod::reset_pool();
    }
    ~CollectionLease() {
        zcls::classes_reset();
        zmod::reset_pool();
        zmod::materials_free();
        zcls::nodes() = std::move(nodes); zcls::lists() = std::move(lists);
        zmod::models() = std::move(models); zmod::materials() = std::move(materials);
        zimg::textures() = *textures;
        std::snprintf(zcls::zbd_path(), 0x30, "%s", world_path.c_str());
        zmod::read_bound() = read_bound;
        zcls::frames() = frames;
        zcls::scene_walk() = *scene_walk;
        zcls::list_walk() = list_walk;
        zmod::light_list() = lights;
        zcls::set_open_hook(open_hook);
        zmod::fog() = model_fog;
        zmod::fog_set_on(model_fog.on);
        zrndr::fog_color() = render_fog_color;
        zrndr::device_fog() = device_fog;
    }
};
// StrictExport owns its raw allocations itself. Detach its pool containers
// before that context frees them, including on an exception halfway through.
struct StrictWorldLease {
    zcls::NodePool nodes = std::move(zcls::nodes());
    zcls::Lists lists = std::move(zcls::lists());
    zmod::ModelPool models = std::move(zmod::models());
    zmod::MaterialTable materials = std::move(zmod::materials());
    zimg::TextureTable textures = zimg::textures();
    StrictWorldLease() {
        zcls::nodes() = {}; zcls::lists() = {}; zmod::models() = {};
        zmod::materials() = {}; zimg::textures() = {};
    }
    ~StrictWorldLease() {
        zcls::nodes() = std::move(nodes); zcls::lists() = std::move(lists);
        zmod::models() = std::move(models); zmod::materials() = std::move(materials);
        zimg::textures() = textures;
    }
};
using Nodes = std::map<std::string, zcls::Node *>;
struct Tree {
    zcls::Node *root = nullptr;
    Nodes nodes;
    ~Tree() {
        if (root)
            zcls::tree_destroy(root);
    }
};
void draw_workspace(zcls::Node *node) {
    require(node != nullptr, "missing native model root");
    // HD replacement does not bypass native projected shadows. Both paths
    // transform the complete model into DrawBuffers' fixed-size workspaces.
    if (node->model)
        require(node->model->count(0x14) <= zmod::kModelVerts &&
                    node->model->count(0x18) <= zmod::kModelVerts &&
                    node->model->count(0x1c) <= node->model->count(0x14),
                std::string(node->name()) +
                    ": native model exceeds the vertex/normal/morph draw workspace");
    // cls_mechlib_json currently writes morph factor 0 at 0x24, disabling
    // morphing. Bound morphs against vertices anyway, including effect trees,
    // so enabling morphing later cannot overrun cam[] or read past vertices.
    for (int i = 0; i < node->child_count(); ++i)
        draw_workspace(node->children[i]);
}
void inventory(Tree &tree, zcls::Node *node) {
    require(node && node->cls() == 5 && node->data, "rig requires Object3d transforms");
    require(tree.nodes.emplace(node->name(), node).second,
            std::string("duplicate rig/control/firepoint name: ") + node->name());
    const auto *matrix = zcls::object3d_matrix(node);
    for (int i = 0; i < 12; ++i)
        require(std::isfinite(matrix[i]), std::string(node->name()) + ": non-finite transform");
    for (int i = 0; i < node->child_count(); ++i)
        inventory(tree, node->children[i]);
}
std::unique_ptr<Tree> model(const fs::path &root, const std::string &path,
                            const std::vector<uint32_t> &materials) {
    const auto text = read(root, path);
    // Reject duplicate JSON keys before passing the document to the existing
    // mechlib compiler. No parallel authoring-format parser lives in Python.
    const auto json = document(text);
    std::vector<uint8_t> bytes;
    std::string why;
    if (!zcls::mechlib_model_from_json(text, &bytes, &why))
        throw std::runtime_error(path + ": " + why);
    if (!model_library_data::rewrite(&bytes, materials, &why, false))
        throw std::runtime_error(path + ": " + why);
    // The mechlib writer walks child_indices. Refuse orphaned nodes and
    // disagreement with parent_indices, which it otherwise does not consume.
    const auto &nodes = json.at("nodes");
    std::set<size_t> reached;
    const auto visit = [&](const auto &self, size_t index, int parent) -> void {
        require(index < nodes.size() && reached.insert(index).second, path + ": invalid topology");
        const auto &n = nodes[index];
        const auto &parents = n.at("parent_indices");
        require((parent < 0 && (parents.is_null() || parents.empty())) ||
                    (parents.is_array() && parents.size() == 1 && parents[0] == parent),
                path + ": parent_indices disagree with child_indices");
        if (n.at("child_indices").is_array())
            for (const auto &child : n.at("child_indices"))
                self(self, child.get<size_t>(), int(index));
    };
    visit(visit, 0, -1);
    require(reached.size() == nodes.size(), path + ": orphaned nodes");
    auto result = std::make_unique<Tree>();
    zutl_zip::ScratchFile file(bytes.data(), bytes.size());
    zcls::TreeReader reader;
    require(file.file != nullptr, path + ": cannot create native reader stream");
    result->root = zcls::read_tree(reader, file.file, nullptr);
    draw_workspace(result->root);
    inventory(*result, result->root);
    return result;
}
namespace math = mw34::donor;
// A node's pose in its tree's space: its parents' transforms applied over its
// own. poses caches each node's result, so use one map per tree.
math::Mat tree_pose(std::map<const zcls::Node *, math::Mat> &poses, const zcls::Node *node) {
    if (const auto found = poses.find(node); found != poses.end())
        return found->second;
    const auto *m = zcls::object3d_matrix(const_cast<zcls::Node *>(node));
    const math::Mat local = {m[0], m[3], m[6], m[9],  m[1], m[4], m[7], m[10],
                             m[2], m[5], m[8], m[11], 0,    0,    0,    1};
    const bool has_parent = node->parent_count() == 1;
    const math::Mat pose =
        has_parent ? math::product(tree_pose(poses, node->parents[0]), local) : local;
    poses[node] = pose;
    return pose;
}
// A borrowed cockpit (stock share cockpit.hud) is the stock tree <stock>.flt,
// read from the admitted stock mechlib only, as hud_model reads it in the game.
std::unique_ptr<Tree> stock_cockpit(const std::vector<std::string> &stocks,
                                    const std::string &stock) {
    auto result = std::make_unique<Tree>();
    {
        StockReadScope scope(stocks);
        zcls::MechLib library;
        zutl_zar::init(library.archive);
        const std::string name = stock + ".flt";
        if (zcls::mechlib_open(library, "zbd\\mechlib.zbd"))
            result->root = zcls::mechlib_load(library, name.c_str());
        zcls::mechlib_close(library);
        zutl_zar::destroy(library.archive);
    }
    require(result->root != nullptr, stock + ": borrowed stock cockpit failed native read");
    draw_workspace(result->root);
    inventory(*result, result->root);
    return result;
}
// The cockpit view's eye is the definition's camera -> attach -> desired_pos,
// which make_cameras reads into the cockpit camera (player_view.cpp). The game
// defaults it to (0, 2, 0), so a forgotten eye still loads and sits wherever
// that lands. An own cockpit must therefore set it, inside its own model.
void cockpit_eye(zrdr::Node *reader, const Tree &cockpit) {
    float eye[3] = {};
    zrdr::Node *camera = zrdr::find(reader, "camera");
    zrdr::Node *attach = camera ? zrdr::find(camera, "attach") : nullptr;
    require(attach && zrdr::get_vec3(attach, "desired_pos", eye),
            "cockpit eye (camera attach desired_pos) is required");
    require(std::isfinite(eye[0]) && std::isfinite(eye[1]) && std::isfinite(eye[2]),
            "cockpit eye is not finite");
    const bool game_default = eye[0] == 0.0f && eye[1] == 2.0f && eye[2] == 0.0f;
    require(!game_default, "cockpit eye is the game default; set it explicitly");
    // The box around every cockpit vertex, in the cockpit tree's space.
    constexpr double kUnset = std::numeric_limits<double>::infinity();
    double lowest[3] = {kUnset, kUnset, kUnset}, highest[3] = {-kUnset, -kUnset, -kUnset};
    std::map<const zcls::Node *, math::Mat> poses;
    for (const auto &[name, node] : cockpit.nodes) {
        // Skip a model with no vertices: model_box would leave the box unset,
        // and a facade (type 1) then mirrors that unset box to an infinite one
        // that would hold any eye. It would also write a non-finite centre
        // into the model header.
        if (!node->model || node->model->count(0x14) == 0)
            continue;
        float box[6] = {float(kUnset),  float(kUnset),  float(kUnset),
                        float(-kUnset), float(-kUnset), float(-kUnset)};
        zmod::model_box(node->model, box);
        if (!(box[0] <= box[3]))
            continue;
        const auto pose = tree_pose(poses, node);
        for (int corner = 0; corner != 8; ++corner) {
            const double point[3] = {box[(corner & 1) ? 3 : 0], box[(corner & 2) ? 4 : 1],
                                     box[(corner & 4) ? 5 : 2]};
            for (int axis = 0; axis != 3; ++axis) {
                const double placed = pose[axis * 4] * point[0] + pose[axis * 4 + 1] * point[1] +
                                      pose[axis * 4 + 2] * point[2] + pose[axis * 4 + 3];
                lowest[axis] = std::min(lowest[axis], placed);
                highest[axis] = std::max(highest[axis], placed);
            }
        }
    }
    // A box test only catches a forgotten or grossly misplaced eye; the margin
    // lets an eye sit just inside a thin canopy shell.
    constexpr double kEyeMargin = 0.25;
    bool inside = lowest[0] <= highest[0];
    for (int axis = 0; axis != 3; ++axis)
        inside = inside && eye[axis] >= lowest[axis] - kEyeMargin &&
                 eye[axis] <= highest[axis] + kEyeMargin;
    require(inside, "cockpit eye is outside the cockpit");
}
// Leg::setup reads feet in hip space and Leg::reach writes hip-frame targets
// directly. All stock controllers use hip-parented feet; nesting them under
// calves applies the leg transform a second time.
const std::map<std::string, std::string> parents = {
    {"hip", ""},       {"torso", "hip"},    {"head", "torso"},   {"larm", "torso"},
    {"rarm", "torso"}, {"lhand", "larm"},   {"rhand", "rarm"},   {"lthigh", "hip"},
    {"rthigh", "hip"}, {"lcalf", "lthigh"}, {"rcalf", "rthigh"}, {"lfoot", "hip"},
    {"rfoot", "hip"}};
void rig(const Tree &tree, const std::string &label, bool distant) {
    // mech_data_model clones the first child; mech_data_lod clones its first
    // child. Validate the actual constructor subtrees, not unused outer nodes.
    require(tree.root->child_count() == 1 && tree.root->children[0]->child_count() >= 1,
            label + ": expected library root -> instance wrapper -> render root");
    const auto *instance = tree.root->children[0];
    const auto *render = instance->children[0];
    const auto *runtime_root = distant ? render : instance;
    for (const auto &[name, parent] : parents) {
        const auto found = tree.nodes.find(name);
        require(found != tree.nodes.end(), label + ": missing part/control " + name);
        const auto *ancestor = found->second;
        while (ancestor != runtime_root && ancestor->parent_count() == 1)
            ancestor = ancestor->parents[0];
        require(ancestor == runtime_root && found->second != instance,
                label + ": control outside runtime constructor subtree: " + name);
        if (!parent.empty()) {
            const auto *node = found->second;
            require(node->parent_count() == 1 && node->parents[0]->name() == parent,
                    label + ": " + name + " must have parent " + parent);
        }
    }
    for (const auto &side : {"l", "r"}) {
        const auto position = [&](const std::string &part) {
            return zcls::object3d_matrix(tree.nodes.at(std::string(side) + part));
        };
        const auto *thigh = position("thigh"), *calf = position("calf"), *foot = position("foot");
        // Match Leg::setup's inverse_transform_points_to and its YZ lengths.
        // A nonzero hip-frame target alone does not establish a calf length.
        const auto inverse_point = [](const float *m, const std::array<float, 3> &p) {
            const float x = p[0] - m[9], y = p[1] - m[10], z = p[2] - m[11];
            return std::array<float, 3>{(x * m[0] + m[1] * y) + m[2] * z,
                                        (m[3] * x + m[5] * z) + m[4] * y,
                                        (m[8] * z + m[7] * y) + m[6] * x};
        };
        const auto ankle = inverse_point(calf, inverse_point(thigh, {foot[9], foot[10], foot[11]}));
        // Leg::setup sums in float as sqrt(y * y + z * z); hypot's extra range
        // would admit lengths the solver itself computes differently.
        const auto thigh_length = std::sqrt(calf[10] * calf[10] + calf[11] * calf[11]);
        const auto calf_length = std::sqrt(ankle[1] * ankle[1] + ankle[2] * ankle[2]);
        require(std::isfinite(thigh_length) && std::isfinite(calf_length),
                label + ": non-finite leg segments");
        require(thigh_length > .001 && calf_length > .001, label + ": zero-length leg segments");
    }
}
void motion(MechAnim &anim, const Nodes &nodes, const std::string &name) {
    require(anim.frame_count >= 2 && anim.part_count >= 4, name + ": empty/one-key motion");
    std::set<std::string> seen;
    for (uint32_t i = 0; i < anim.part_count; ++i) {
        const auto *part = anim.parts[i];
        if (!part) // The native action loader retires unused channels.
            continue;
        require(part->name && seen.insert(part->name).second, name + ": duplicate motion channel");
        require(nodes.count(part->name),
                name + ": motion channel has no rig control: " + part->name);
        require(part->translations && part->rotations, name + ": missing motion keys");
        for (uint32_t k = 0; k <= anim.frame_count; ++k) {
            double norm = 0;
            for (int c = 0; c < 3; ++c)
                require(std::isfinite(part->translations[k * 3 + c]),
                        name + ": non-finite translation");
            for (int c = 0; c < 4; ++c) {
                const double q = part->rotations[k * 4 + c];
                norm += q * q;
            }
            require(std::isfinite(norm) && std::abs(norm - 1) < .02, name + ": invalid quaternion");
        }
    }
    anim.find_parts();
    require(anim.feet[0] && anim.feet[1] && anim.hip_part && anim.torso_part,
            name + ": missing feet/hip/torso channels");
}
std::unique_ptr<MechAnim> own_motion(const fs::path &root, const std::string &name,
                                     const Nodes &nodes) {
    identifier(name);
    const auto text = read(root, "zbd/motion/" + name + ".json");
    document(text);
    std::vector<uint8_t> bytes;
    std::string why;
    reader_result(zsis::motion_from_json(text, &bytes, &why), name + ": ", why);
    zutl_zip::ScratchFile file(bytes.data(), bytes.size());
    auto result = std::make_unique<MechAnim>();
    require(file.file && result->read(file.file, int64_t(bytes.size())),
            name + ": native motion read failed");
    motion(*result, nodes, name);
    return result;
}
// Validate the shapes consumed unchecked by the legacy definition reader before
// invoking it. Typed data is still interpreted by zrdr and MechDfn themselves.
void definition_shapes(zrdr::Node *tree) {
    for (const char *key : {"firepoints", "configurations", "skins"}) {
        auto *node = zrdr::find(tree, key);
        require(node && node->type == zrdr::List && node->list[0].i >= 3 &&
                    node->list[0].i % 2 == 1,
                std::string("definition requires nonempty name/body pairs: ") + key);
        std::set<std::string> names;
        for (int i = 1; i < node->list[0].i; i += 2) {
            require(node->list[i].type == zrdr::String && node->list[i + 1].type == zrdr::List,
                    std::string("invalid definition pair: ") + key);
            require(names.insert(node->list[i].s).second,
                    std::string("duplicate definition name: ") + key);
            auto *body = &node->list[i + 1];
            if (std::string(key) == "skins") {
                const auto named_texture = [](const zrdr::Node &entry) {
                    return entry.type == zrdr::String && entry.s && entry.s[0] != '\0';
                };
                const bool damage = std::string_view(node->list[i].s) == "damage";
                const int primary_size = node->list[2].list[0].i;
                if (damage)
                    require(i != 1 && body->list[0].i == primary_size,
                            "damage skin must match the primary skin slot count");
                if (i != 1 && !damage) {
                    require(primary_size > 1 && body->list[0].i == 2 &&
                                named_texture(body->list[1]),
                            "alternate skin requires one suffix and a nonempty primary skin");
                    continue;
                }
                for (int k = 1; k < body->list[0].i; ++k) {
                    const auto &entry = body->list[k];
                    const bool alias = entry.type == zrdr::List && entry.list[0].i == 3 &&
                                       named_texture(entry.list[1]) && named_texture(entry.list[2]);
                    require(named_texture(entry) || alias ||
                                (damage && entry.type == zrdr::Int && entry.i == 0),
                            "invalid skin texture, alias, or damage slot");
                }
            }
            if (std::string(key) != "configurations")
                continue;
            for (const char *family : {"weapons", "equipment"}) {
                auto *list = zrdr::find(body, family);
                if (!list)
                    continue;
                require(list->type == zrdr::List, std::string(family) + ": expected list");
                for (int n = 1; n < list->list[0].i; ++n) {
                    const auto &entry = list->list[n];
                    require(entry.type == zrdr::List && entry.list[0].i >= 3 &&
                                entry.list[1].type == zrdr::String &&
                                entry.list[2].type == zrdr::String,
                            std::string(family) + ": invalid item or missing firepoint/part");
                    if (std::string(family) == "weapons")
                        require(weapon_index(entry.list[1].s) >= 0,
                                "unknown weapon in configuration");
                    else
                        require(equip_kind(entry.list[1].s) >= 0 && part_id(entry.list[2].s) >= 0,
                                "unknown equipment or part in configuration");
                    if (std::string(family) == "equipment")
                        require(entry.list[0].i <= 4 &&
                                    (entry.list[0].i == 3 || entry.list[3].type == zrdr::String),
                                "equipment tech must be a string");
                    if (auto *ammo = zrdr::find(const_cast<zrdr::Node *>(&entry), "ammo"))
                        require(ammo->type == zrdr::List && ammo->list[0].i >= 2 &&
                                    ammo->list[1].type == zrdr::Int && ammo->list[1].i >= 0,
                                "ammo requires a nonnegative integer count");
                }
            }
        }
    }
}
enum class WeaponUse { fitted, burst_projectile };

bool has_lab_mass(const WeaponLab &lab) {
    return lab.weight[0] > 0 || lab.weight[1] > 0;
}

struct Context {
    fs::path payload, root;
    std::string roster, model_name;
    Json recipe;
    std::vector<std::string> stocks;
    std::map<std::string, StockShare> shares;
    NamedOverlays overlays;
    std::map<std::string, std::vector<uint8_t>> effects;
    std::map<std::string, std::map<std::string, std::vector<uint8_t>>> stock_effects;
    std::set<std::string> services, used_services;
    std::map<std::string, std::string> stock_missing_nodes;
    std::map<std::string, std::set<std::string>> stock_nodes;
    std::vector<Json> effect_documents;
    std::map<std::string, WeaponLab> weapons;
    std::set<std::string> absent_services;
    std::map<std::string, bool> checked_sounds;
    std::set<std::string> stock_sounds, stock_sound_sets, stock_motions, stock_effect_names,
        stock_images;
    std::set<std::string> used_sounds, used_images;
    std::vector<std::string> *notes;
    bool collecting = false;
    Json collected = Json::object();
    std::map<std::string, Json> sound_evidence, reader_evidence;
    std::map<std::string, Json> own_effect_evidence;
    std::map<std::string, Json> own_node_evidence;
    std::map<std::string, Json> world_evidence;
    std::map<std::string, Json> opened_stock_wavs;
    std::set<std::string> active_weapons;
    size_t stock_animation_bytes = 0;
    size_t evidence_rows = 0;
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();

    void deadline() const {
        require(std::chrono::steady_clock::now() - started < std::chrono::seconds(120),
                "native inventory time limit");
    }
    void record(const std::string &kind, const std::string &name, const std::string &origin) {
        if (!collecting) return;
        deadline();
        StockReadScope scope(stocks);
        const auto normalized = content_io::lower(name);
        require(!normalized.empty() && normalized.size() <= 63 &&
                    normalized.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") == std::string::npos &&
                    normalized.find("..") == std::string::npos, "unsafe stock service identity: " + name);
        const auto key = kind + "." + normalized;
        auto evidence = Json::array(), worlds = Json::array();
        if (kind == "sound" && sound_evidence.count(name))
            evidence = sound_evidence.at(name);
        if (origin == "own" && kind == "effect" && own_effect_evidence.count(name)) {
            auto row = own_effect_evidence.at(name);
            row["lookup_name"] = name;
            evidence.push_back(row);
        }
        if (origin == "own" && kind == "node" && own_node_evidence.count(name)) {
            auto row = own_node_evidence.at(name);
            row["lookup_name"] = name;
            evidence.push_back(row);
        }
        if (origin != "own" && (kind == "effect" || kind == "node" || kind == "model-animation"))
            for (const auto &[world, defs] : stock_effects) {
                worlds.push_back(world);
                if (kind == "effect" && defs.count(name)) {
                    const auto &bytes = defs.at(name);
                    auto row = digest_bytes("zbd/" + world + "/anim/" + name, bytes.data(), bytes.size());
                    row["container"] = "zbd/" + world + "/anim.zbd";
                    row["member"] = name;
                    row["lookup_name"] = name;
                    evidence.push_back(row);
                } else if (world_evidence.count(world)) {
                    auto row = world_evidence.at(world);
                    row["lookup_name"] = name;
                    evidence.push_back(row);
                }
            }
        if (evidence.empty()) {
            const std::string logical = kind == "weapon" ? "zbd/weapons.zrd" : "zbd/sounds.zrd";
            if (reader_evidence.count(logical)) {
                auto row = reader_evidence.at(logical);
                row["lookup_name"] = name;
                evidence.push_back(row);
            }
        }
        for (const auto &row : evidence) {
            require(pack_relative_path_valid(row.at("path").get<std::string>()),
                    "unsafe evidence path: " + row.at("path").get<std::string>());
            if (row.contains("container"))
                require(pack_relative_path_valid(row.at("container").get<std::string>()),
                        "unsafe evidence container path");
            if (row.contains("member"))
                require(pack_relative_path_valid(row.at("member").get<std::string>()),
                        "unsafe evidence member path");
        }
        if (collected.contains(key)) {
            require(collected.at(key).at("source") == origin,
                    "conflicting inventory service outcomes: " + key);
            for (const auto &row : evidence) {
                auto &rows = collected[key]["evidence"];
                if (std::find(rows.begin(), rows.end(), row) == rows.end()) {
                    require(++evidence_rows <= 65536, "inventory lookup evidence limit");
                    rows.push_back(row);
                }
            }
            return;
        }
        require(collected.size() < 4096, "inventory service count limit");
        require(evidence.size() <= 65536 - evidence_rows, "inventory lookup evidence limit");
        evidence_rows += evidence.size();
        collected[key] = {{"kind", kind}, {"name", normalized}, {"source", origin},
                          {"worlds", worlds}, {"evidence", evidence}};
    }

    void note(const std::string &kind, const std::string &name, const std::string &origin) {
        notes->push_back(roster + " " + kind + " " + name + " <- " + origin);
    }
    bool model_resource(const std::string &name, bool sound = false) const {
        if (name.rfind(model_name + "_", 0) == 0)
            return true;
        for (int i = 0; i < 11; ++i) {
            std::string suffix = soil_name(i);
            suffix[0] = char(suffix[0] - 'a' + 'A');
            const auto soil = model_name + suffix;
            if (name == (sound ? content_io::lower(soil) : soil))
                return true;
        }
        return false;
    }
    void motion_name(const std::string &name) const {
        require(name.rfind(model_name + "_", 0) == 0 &&
                    !stock_motions.count(content_io::lower(name)),
                "complete source cannot replace a stock/global motion: " + name);
    }
    bool own_sound(const std::string &name, bool mech_only = false) {
        for (const auto &sound : overlays.sounds)
            if (sound->name == content_io::lower(name)) {
                // Voice and steps use mech. Effect sounds may also use common;
                // both sets are loaded in every admitted mission world.
                require(stock_sound_sets.count(sound->set) &&
                            (sound->set == "mech" || (!mech_only && sound->set == "common")),
                        name + ": own sound requires a loaded " +
                            (mech_only ? "mech set" : "mech/common set"));
                const auto bytes = read_named_resource(*sound, true);
                if (opened_files)
                    opened_files->insert(
                        fs::absolute(sound->root / sound->file).lexically_normal());
                zsnd::Wave wave;
                wave.bytes.assign(bytes.begin(), bytes.end());
                require(zsnd::wave_parse(wave) && wave.has_format && !zsnd::wave_broken(wave),
                        name + ": own WAV failed native decoding");
                if (collecting) {
                    auto row = digest_bytes("payload/mod/" + sound->file, bytes.data(), bytes.size());
                    row["lookup_name"] = name;
                    sound_evidence[name] = Json::array({row});
                }
                used_sounds.insert(sound->name);
                return true;
            }
        return false;
    }
    bool own_image(const std::string &name) {
        for (const auto &image : overlays.images)
            if (image.name == content_io::lower(name)) {
                const auto bytes = read_named_resource(image, false);
                if (opened_files)
                    opened_files->insert(fs::absolute(image.root / image.file).lexically_normal());
                zutl_zip::ScratchFile file(bytes.data(), bytes.size());
                auto *texture =
                    file.file ? zimg::read_texture(file.file, int64_t(bytes.size())) : nullptr;
                require(texture != nullptr, name + ": own image failed native decoding");
                zimg::free_texture(texture);
                used_images.insert(image.name);
                return true;
            }
        return false;
    }
    bool stock_sound(const std::string &name) {
        if (checked_sounds.count(name))
            return checked_sounds.at(name);
        StockReadScope scope(stocks);
        auto tree = stock_reader("zbd/sounds.zrd");
        if (!tree) {
            require(!collecting, "stock sound definitions missing or corrupt");
            return checked_sounds[name] = false;
        }
        SoundLease lease;
        zsnd::read_syntax2(tree.get(), nullptr, 0);
        std::set<std::string> active;
        const auto check = [&](const auto &self, const std::string &key) -> bool {
            if (checked_sounds.count(key))
                return checked_sounds.at(key);
            require(active.size() < 32 && active.insert(key).second,
                    "cyclic/deep stock sound group: " + key);
            bool found = false;
            for (const auto *set : zsnd::state().sets)
                for (const auto &sound : set->sounds)
                    if (sound.name && key == sound.name) {
                        zsnd::Wave wave;
                        zsnd::StockWaveEvidence evidence;
                        found = zsnd::read_stock_wave(sound, wave, collecting ? &evidence : nullptr);
                        require(evidence.error.empty(), evidence.error);
                        std::string alias;
                        float trim = 0;
                        if (!found && sound.file &&
                            patch12::wave_alias(sound.file, &alias, &trim)) {
                            auto compatible = sound;
                            compatible.file = alias.c_str();
                            found = zsnd::read_stock_wave(compatible, wave, collecting ? &evidence : nullptr) &&
                                    double(wave.data_size) > trim * wave.format.avg_bytes_per_sec;
                            require(evidence.error.empty(), evidence.error);
                            if (found)
                                notes->push_back("stock compatibility sound " + key + " <- " +
                                                 alias);
                        }
                        if (!found)
                            notes->push_back("stock sound " + key + " missing native WAV " +
                                             (sound.file ? sound.file : "(none)"));
                        if (collecting) {
                            auto rows = Json::array();
                            auto definition = reader_evidence.at("zbd/sounds.zrd");
                            definition["lookup_name"] = key;
                            rows.push_back(definition);
                            if (found) {
                                const std::string member = zutl::host(evidence.member.c_str());
                                require(pack_relative_path_valid(member),
                                        "unsafe stock WAV evidence path: " + member);
                                auto row = digest_bytes(member, wave.bytes.data(), wave.bytes.size());
                                row["lookup_name"] = key;
                                if (!evidence.container.empty()) {
                                    const std::string container = zutl::host(evidence.container.c_str());
                                    require(pack_relative_path_valid(container),
                                            "unsafe stock WAV container path: " + container);
                                    row["container"] = container;
                                    row["member"] = member;
                                } else {
                                    const auto resolved_stock = zutl::any_case(stocks.front(), "");
                                    require(!resolved_stock.empty() &&
                                                content_io::metadata_file(fs::u8path(resolved_stock), member),
                                            "unsafe or linked loose stock WAV: " + member);
                                    opened_stock_wavs[content_io::lower(member)] =
                                        digest_bytes(member, wave.bytes.data(), wave.bytes.size());
                                }
                                rows.push_back(row);
                            }
                            sound_evidence[key] = rows;
                        }
                        active.erase(key);
                        return checked_sounds[key] = found;
                    }
            if (const auto *group = zsnd::find_group(key.c_str())) {
                if (collecting) {
                    auto definition = reader_evidence.at("zbd/sounds.zrd");
                    definition["lookup_name"] = key;
                    sound_evidence[key] = Json::array({definition});
                }
                found = !group->entries.empty();
                for (const auto &entry : group->entries)
                    for (const auto *step = &entry; step; step = step->next)
                        if (step->name && std::string(step->name) != "NULL")
                        {
                            found = self(self, step->name) && found;
                            if (collecting && sound_evidence.count(step->name)) {
                                auto &group_rows = sound_evidence[key];
                                for (const auto &row : sound_evidence.at(step->name))
                                    if (std::find(group_rows.begin(), group_rows.end(), row) == group_rows.end())
                                        group_rows.push_back(row);
                            }
                        }
            }
            active.erase(key);
            if (!found)
                notes->push_back("stock sound/group unresolved: " + key);
            return checked_sounds[key] = found;
        };
        const bool found = check(check, name);
        return found;
    }
    bool stock_effect(const std::string &name) {
        require(!stock_effects.empty(), "no admitted stock worlds");
        for (const auto &[world, defs] : stock_effects)
            if (!defs.count(name)) {
                notes->push_back("stock effect unavailable in " + world + ": " + name);
                if (stock_missing_nodes.count(world + "/" + name))
                    notes->push_back("missing stock effect node " +
                                     stock_missing_nodes.at(world + "/" + name));
                return false;
            }
        return true;
    }
    void service(const std::string &kind, const std::string &name) {
        const auto key = kind + "/" + content_io::lower(name);
        if ((kind == "sound" && own_sound(name)) || (kind == "effect" && effects.count(name)) ||
            (collecting && kind == "node" && own_node_evidence.count(name))) {
            record(kind, name, "own");
            return;
        }
        require(collecting || services.count(key), "undeclared stock service " + key);
        used_services.insert(key);
        bool found = false;
        if (kind == "sound")
            found = stock_sound(name);
        else if (kind == "effect")
            found = stock_effect(name);
        else if (kind == "node") {
            found = !stock_nodes.empty();
            for (const auto &[world, nodes] : stock_nodes)
                found = nodes.count(name) != 0 && found;
        } else if (kind == "weapon")
            found = weapons.count(content_io::lower(name)) != 0;
        if (collecting) {
            require(found || kind == "sound", "missing required stock service " + key);
            record(kind, name, found ? "stock" : "absent");
        }
        require(collecting || found == (absent_services.count(key) == 0),
                "stock service outcome differs from declaration " + key);
        note(kind, name,
             found ? "explicit stock service"
                   : "intentionally absent stock WAV (optional native sound)");
    }
    void projectile_model_animation(const std::string &name) {
        const auto normalized = content_io::lower(name);
        const auto key = "model-animation/" + normalized;
        if (collecting && !effects.count(name) && !stock_effect_names.count(normalized)) {
            require(!stock_effects.empty(), "no admitted stock worlds");
            record("model-animation", name, "absent");
            return;
        }
        if (collecting || !absent_services.count(key)) {
            service("effect", name);
            return;
        }
        // The native flyout attaches its tracer model when MODEL_ANIMATION is null.
        // Absence differs from an authored stock animation with missing node resources.
        require(!stock_effects.empty(), "no admitted stock worlds");
        require(!stock_effect_names.count(normalized),
                "stock projectile model animation is present " + name);
        used_services.insert(key);
        note("model animation", name, "intentionally absent stock flyout animation");
    }
    std::shared_ptr<zrdr::Node> stock_reader(const char *name) {
        StockReadScope scope(stocks);
        ReaderLease lease;
        const auto bank = stock_file("zbd/reader.zbd");
        if (!bank.empty())
            require(zrdr::open_archive("zbd/reader.zbd", false), "stock reader bank corrupt");
        if (collecting &&
            (bank.empty() || !zrdr::find_in_archives(fs::path(name).filename().string().c_str()))) {
            const auto loose = stock_file(name);
            if (!loose.empty()) {
                std::string text, why;
                reader_result(content_io::read_text(fs::u8path(loose), 16 * 1024 * 1024, &text, &why),
                              std::string(name) + ": ", why);
                zutl_zip::ScratchFile scratch(text.data(), text.size());
                require(scratch.file != nullptr, std::string(name) + ": cannot create reader stream");
                why = zrdr::text_error(scratch.file);
                require(why.empty(), std::string(name) + ": corrupt loose native reader: " + why);
            }
        }
        std::shared_ptr<zrdr::Node> result(zrdr::load(name), zrdr::free_node);
        require(!collecting || zrdr::load_notes().empty(), std::string(name) + ": corrupt native reader entry");
        if (result && !bank.empty())
            patch12::on_load("zbd/reader.zbd", fs::path(name).filename().string().c_str(), result.get());
        if (collecting && result && std::string(name) == "zbd/sounds.zrd")
            sound_reader_shape(result.get());
        if (collecting && result) {
            std::string text;
            require(zrdr::to_json(*result, &text), "nonfinite stock reader");
            document(text);
            reader_evidence[name] = digest_bytes(std::string(name) + ".decoded.json", text.data(), text.size());
        }
        return result;
    }
    void reserve_stock_names() {
        auto reader = stock_reader("zbd/sounds.zrd");
        require(bool(reader), "stock sound definitions missing");
        {
        SoundLease lease;
        zsnd::read_syntax2(reader.get(), nullptr, 0);
        for (const auto *set : zsnd::state().sets) {
            stock_sound_sets.insert(set->name);
            for (const auto &sound : set->sounds)
                if (sound.name)
                    stock_sounds.insert(content_io::lower(sound.name));
        }
        if (zsnd::state().groups)
            for (const auto *group : *zsnd::state().groups)
                if (group->name)
                    stock_sounds.insert(content_io::lower(group->name));
        }

        StockReadScope scope(stocks);
        // Reserve even unused stock entries: overlay admission must not depend
        // on which stock motion happens to be referenced by this recipe.
        for (const auto &stock : stocks) {
            const auto path = zutl::any_case(stock, "zbd/motion.zbd");
            if (path.empty())
                continue;
            zutl_zar::Archive archive;
            zutl_zar::init(archive);
            const bool opened = zutl_zar::open_resolved(archive, path);
            if (opened)
                for (int i = 0; i < archive.count; ++i) {
                    const auto &name = archive.entries[i].name;
                    const auto end = std::find(std::begin(name), std::end(name), '\0');
                    stock_motions.insert(content_io::lower(std::string(std::begin(name), end)));
                }
            zutl_zar::destroy(archive);
            require(opened, "stock motion bank unreadable");
        }
        // Image lookup ignores case and overlays precede the stock image bank.
        // Reserve its whole admitted table, including images this source never uses.
        for (const auto &stock : stocks) {
            StockReadScope image_scope({stock});
            struct ImageBankLease {
                zimg::State saved = std::move(zimg::state());
                zimg::Library library{};
                ~ImageBankLease() {
                    zimg::close(library);
                    std::free(library.entries);
                    for (auto *palette : zimg::state().palettes)
                        std::free(palette);
                    zimg::state() = std::move(saved);
                }
            } bank;
            zimg::state() = {};
            zimg::state().dir = "zbd/";
            std::snprintf(bank.library.name, sizeof bank.library.name, "image");
            bank.library.r_prefix = true;
            bank.library.needs_resolve = true;
            require(zimg::open(bank.library), "stock image bank unreadable");
            for (int i = 0; i < bank.library.header.texture_count; ++i)
                stock_images.insert(content_io::lower(bank.library.entries[i].name));
        }
    }
    void weapon(const std::string &name, WeaponUse use = WeaponUse::fitted) {
        const auto key = content_io::lower(name);
        require(!active_weapons.count(key), "cyclic stock weapon reference: " + name);
        const auto require_fitted_mass = [&](const WeaponLab &lab) {
            require(use == WeaponUse::burst_projectile || has_lab_mass(lab),
                    "stock weapon has no native lab mass " + name);
        };
        if (const auto found = weapons.find(key); found != weapons.end()) {
            require_fitted_mass(found->second);
            return;
        }
        require(active_weapons.size() < 32, "stock weapon reference depth limit");
        active_weapons.insert(key);
        struct WeaponLease {
            std::set<std::string> &active;
            std::string key;
            ~WeaponLease() { active.erase(key); }
        } weapon_lease{active_weapons, key};
        auto reader = stock_reader("zbd/weapons.zrd");
        auto *list = zrdr::find(reader.get(), "BALLISTICS");
        require(list && list->type == zrdr::List, "stock weapon reader is missing BALLISTICS");
        zrdr::Node *body = nullptr;
        for (int i = 1; i + 1 < list->list[0].i; i += 2) {
            auto *candidate = &list->list[i + 1];
            const char *title = zrdr::get_string(candidate, "NAME");
            if (!title)
                title = list->list[i].s;
            if (content_io::lower(title) == key)
            {
                require(body == nullptr, "ambiguous stock weapon identity: " + name);
                body = candidate;
            }
        }
        require(body, "unresolved stock weapon " + name);
        std::vector<std::pair<std::string, std::string>> dependencies;
        struct Hooks {
            zwep::InitHooks saved = zwep::init_hooks();
            std::vector<std::pair<std::string, std::string>> *saved_sink = dependency_sink;
            ~Hooks() {
                zwep::init_hooks() = saved;
                dependency_sink = saved_sink;
            }
        } hooks;
        dependency_sink = &dependencies;
        zwep::init_hooks() = {};
        zwep::init_hooks().sound = [](const char *value) -> void * {
            dependency_sink->emplace_back("sound", value);
            return nullptr;
        };
        zwep::init_hooks().anim = [](const char *value) -> void * {
            dependency_sink->emplace_back("effect", value);
            return nullptr;
        };
        zwep::init_hooks().find_node = [](int, const char *value) -> void * {
            dependency_sink->emplace_back("node", value);
            return nullptr;
        };
        zwep::init_hooks().effect = [](const char *value) -> int {
            dependency_sink->emplace_back("procedural-effect", value);
            return 0;
        };
        // The native reader produces dependency names. Null handles here are
        // observations, never simulated API success or resources used in play.
        zwep::Effect effect;
        zwep::read_effect(body, &effect, "FIRE");
        zwep::read_effect(body, &effect, "FLYOUT", [](const char *value) -> void * {
            dependency_sink->emplace_back("model-animation", value);
            return nullptr;
        });
        if (auto *impact = zrdr::find(body, "IMPACT"))
            for (const auto &soil : zmod::soil_names())
                zwep::read_effect(impact, &effect, soil.c_str());
        zwep::WeaponDef def;
        def.name = name.c_str();
        WeaponType type(body, &def);
        WeaponLab lab{};
        for (int i = 0; i < 2; ++i) {
            lab.weight[i] = type.lab[i].tons;
            lab.slots[i] = type.lab[i].slots;
        }
        lab.ammo_weight = type.tons_per_round;
        require_fitted_mass(lab);
        weapons.emplace(key, lab);
        for (const auto &[kind, target] : dependencies)
            note("weapon reference", target, "native " + kind + " lookup (validation follows)");
        service("weapon", name);
        for (const auto &[kind, target] : dependencies) {
            require(kind != "procedural-effect",
                    "complete v1 cannot validate procedural weapon effect " + target);
            if (kind == "model-animation")
                projectile_model_animation(target);
            else
                service(kind, target);
        }
        if (const char *burst = zrdr::get_string(zrdr::find(body, "BURST"), "wep"))
            weapon(burst, WeaponUse::burst_projectile);
        if (const char *strike = zrdr::get_string(body, "U_DESIGNATE_AIRSTRIKE"))
            weapon(strike);
    }
    void resource(const std::string &kind, const std::string &slot, const std::string &name,
                  const Nodes &nodes, const Nodes *low_nodes = nullptr) {
        identifier(name, kind == "voice" ? 63 : 31);
        const auto found = shares.find(kind + "/" + slot);
        const auto own_cockpit_tree = root / ("zbd/mechlib/" + name + ".flt.json");
        const bool own = kind == "motion"    ? fs::exists(root / ("zbd/motion/" + name + ".json"))
                         : kind == "effect"  ? effects.count(name) != 0
                         : kind == "voice"   ? own_sound(name, true)
                         : kind == "cockpit" ? fs::exists(own_cockpit_tree)
                                             : own_image(name);
        require(!(own && found != shares.end()),
                kind + "." + slot + ": both own and shared: " + name);
        require(own || found != shares.end(),
                kind + "." + slot + ": missing own resource or explicit stock share: " + name);
        if (!own && kind == "effect")
            require(stock_effect(found->second.stock),
                    name + ": shared effect has missing stock world nodes");
        if (kind == "motion") {
            if (own) {
                motion_name(name);
                auto action = own_motion(root, name, nodes);
                for (const char *leg : {"lthigh", "rthigh", "lcalf", "rcalf"})
                    require(action->find_part(leg, true),
                            name + ": action missing leg channel " + leg);
                if (low_nodes)
                    motion(*action, *low_nodes, name);
            } else {
                StockReadScope scope(stocks);
                std::unique_ptr<MechAction> action(
                    load_stock_action(found->second.stock.c_str(), 20));
                require(bool(action), name + ": stock action failed native read");
                motion(*action, nodes, found->second.stock);
                if (low_nodes)
                    motion(*action, *low_nodes, found->second.stock);
            }
        }
        note(kind + "." + slot, name, own ? "payload" : "stock " + found->second.stock);
    }
};

void load_stock_worlds(Context &c) {
            StockReadScope stock_scope(c.stocks);
            for (const auto &stock : c.stocks) {
                const auto resolved_stock = zutl::any_case(stock, "");
                require(!resolved_stock.empty() && fs::is_directory(fs::u8path(resolved_stock)),
                        "stock root missing or not a directory: " + stock);
                const auto folder = zutl::any_case(resolved_stock, "zbd");
                require(!folder.empty(), "stock zbd folder missing");
                size_t worlds = 0;
                for (const auto &entry : fs::directory_iterator(fs::u8path(folder))) {
                    c.deadline();
                    require(++worlds <= 256, "stock world count limit");
                    if (!entry.is_directory())
                        continue;
                    const auto bank = zutl::any_case(entry.path().u8string(), "anim.zbd");
                    if (bank.empty())
                        continue;
                    const auto world = content_io::lower(entry.path().filename().string());
                    if (!c.stock_effects.count(world)) {
                        zcls::ZbdReadContext proof(zcls::ZbdReadMode::StrictExport);
                        std::unique_ptr<StrictWorldLease> isolated;
                        if (c.collecting) isolated = std::make_unique<StrictWorldLease>();
                        auto &defs = c.stock_effects[world];
                        const auto logical = fs::u8path(bank)
                                                 .lexically_relative(fs::u8path(resolved_stock))
                                                 .generic_u8string();
                        const auto bytes =
                            read(fs::u8path(resolved_stock), logical, 64 * 1024 * 1024);
                        require(bytes.size() <= 128ull * 1024 * 1024 - c.stock_animation_bytes,
                                "stock animation collection exceeds 128 MiB");
                        c.stock_animation_bytes += bytes.size();
                        std::vector<anim_defs::DefSpan> spans;
                        require(
                            anim_defs::def_spans(reinterpret_cast<const uint8_t *>(bytes.data()),
                                                 bytes.size(), &spans),
                            world + ": invalid native animation bank");
                        if (c.collecting) {
                            const auto logical_world = "zbd/" + world + "/gamez.zbd";
                            const auto file = stock_file(logical_world.c_str());
                            require(!file.empty(), world + ": missing stock world nodes");
                            c.world_evidence[world] = digest_file(fs::u8path(file), logical_world);
                            require(c.world_evidence[world].at("bytes").get<uint64_t>() <= 512ull * 1024 * 1024,
                                    world + ": stock world byte limit");
                            proof.expected = {logical_world,
                                              c.world_evidence[world].at("sha256").get<std::string>(),
                                              c.world_evidence[world].at("bytes").get<uint64_t>(), {}};
                        }
                        require(zcls::read_zbd(("zbd/" + world + "/gamez.zbd").c_str(),
                                              c.collecting ? &proof : nullptr) == 0,
                                world + ": native world node read failed");
                        for (size_t i = 1; i < spans.size(); ++i) {
                            const auto &span = spans[i];
                            const auto name =
                                bytes.substr(span.at, bytes.find('\0', span.at) - span.at);
                            c.stock_effect_names.insert(content_io::lower(name));
                            std::vector<uint8_t> def(bytes.begin() + span.at,
                                                     bytes.begin() + span.at + span.size);
                            std::string missing;
                            if (anim_defs::def_nodes_found(def, &missing))
                                defs.emplace(name, std::move(def));
                            else
                                c.stock_missing_nodes[world + "/" + name] = missing;
                        }
                        for (int i = 0; i < zcls::nodes().capacity; ++i)
                            if (const auto *node = zcls::node_at(i);
                                node && (node->link & zcls::kNodeLive))
                                c.stock_nodes[world].insert(node->name());
                        for (const char *stub : {"lleg_stub01.flt", "rleg_stub01.flt",
                                                 "larm_stub01.flt", "rarm_stub01.flt"})
                            require(zcls::list_find_by_name(zcls::kAllNodes, stub),
                                    world + ": missing stock stub node " + stub);
                        if (!c.collecting) {
                            zcls::classes_reset();
                            zmod::reset_pool();
                        }
                    }
                }
            }

}

void load_own_effects(Context &c) {
        std::string why;
        const auto anim_folder = c.root / "zbd/anim";
        if (fs::is_directory(anim_folder))
            for (const auto &entry : fs::directory_iterator(anim_folder)) {
                const auto name = entry.path().filename().string();
                if (name.size() >= 9 && name.substr(name.size() - 9) == ".flt.json") {
                    require(name.rfind(c.model_name + "_", 0) == 0,
                            "complete source cannot replace a stock/global effect node: " + name);
                    const auto node_text = read(c.root, "zbd/anim/" + name);
                    const auto node_doc = document(node_text);
                    if (c.collecting)
                        for (size_t i = 0; i < node_doc.at("nodes").size(); ++i) {
                            const auto &node = node_doc.at("nodes").at(i);
                            const auto node_name = i == 0 ? name.substr(0, name.size() - 5)
                                                         : node.at("name").get<std::string>();
                            require(node_name.rfind(c.model_name + "_", 0) == 0,
                                    "own effect node conflicts with stock/global namespace: " + node_name);
                            require(c.own_node_evidence.emplace(node_name,
                                digest_bytes("payload/mod/zbd/anim/" + name, node_text.data(), node_text.size())).second,
                                "duplicate own effect node name: " + node_name);
                        }
                    for (const auto &mat : node_doc.at("materials"))
                        if (mat.contains("Textured"))
                            require(c.own_image(mat.at("Textured").at("texture_name")),
                                    "effect node texture missing from payload");
                    reader_result(anim_defs::node_file_reads(entry.path().u8string(), &why),
                                  "effect node: ", why);
                    auto *node = anim_defs::load_node_file(entry.path().u8string(), &why);
                    require(node != nullptr, "effect node: " + why);
                    zcls::node_set_name(node, name.substr(0, name.size() - 5).c_str());
                }
            }
        if (fs::is_directory(anim_folder))
            for (const auto &entry : fs::directory_iterator(anim_folder)) {
                const auto name = entry.path().filename().string();
                if (entry.path().extension() != ".json" ||
                    name.find(".flt.json") != std::string::npos || name.rfind("si-script-", 0) == 0)
                    continue;
                std::vector<uint8_t> bytes;
                std::string key;
                const auto text = read(c.root, "zbd/anim/" + name);
                const auto doc = document(text);
                const auto effect_name = doc.at("anim_name").get<std::string>();
                if (c.collecting)
                    c.own_effect_evidence[effect_name] = digest_bytes("payload/mod/zbd/anim/" + name, text.data(), text.size());
                require(c.model_resource(effect_name) &&
                            !c.stock_effect_names.count(content_io::lower(effect_name)),
                        "complete source cannot replace a stock/global effect");
                require(doc.at("sequences").is_array() && !doc.at("sequences").empty(),
                        "required authored effects must have executable sequences");
                bool events = false;
                for (const auto &sequence : doc.at("sequences"))
                    events |= sequence.at("events").is_array() && !sequence.at("events").empty();
                require(events, "required authored effect cannot be an empty replacement");
                for (const char *unsupported : {"puffers", "dynamic_sounds", "effects"})
                    require(doc.at(unsupported).is_null() || doc.at(unsupported).empty(),
                            std::string("complete v1 cannot validate authored ") + unsupported +
                                "; use self-contained nodes or explicit stock effect shares");
                c.effect_documents.push_back(doc);
                const auto file = [&](const std::string &path) {
                    return read(c.root, "zbd/anim/" + path);
                };
                reader_result(zeff::anim_def_from_json(text, file, &bytes, &key, &why),
                              "effect " + name + ": ", why);
                reader_result(anim_defs::def_nodes_found(bytes, &why),
                              "effect " + name + " missing node: ", why);
                require(
                    c.effects.emplace(reinterpret_cast<const char *>(bytes.data()), bytes).second,
                    "duplicate effect name");
            }
        require(!c.stock_effects.empty(), "no admitted stock worlds");
}

void traverse_own_effects(Context &c) {
        std::map<std::string, std::vector<std::string>> effect_refs;
        for (const auto &doc : c.effect_documents) {
            const std::string name = doc.at("anim_name");
            c.record("effect", name, "own");
            if (doc.at("static_sounds").is_array())
                for (const auto &sound : doc.at("static_sounds")) {
                    const std::string target = sound.at("name");
                    if (!c.own_sound(target) || c.collecting)
                        c.service("sound", target);
                }
            if (doc.at("anim_refs").is_array())
                for (const auto &ref : doc.at("anim_refs")) {
                    require(ref.contains("CallAnimation"),
                            "complete v1 cannot validate object connectors");
                    effect_refs[name].push_back(ref.at("CallAnimation").at("name"));
                }
            if (doc.at("activ_prereqs").is_array())
                for (const auto &ref : doc.at("activ_prereqs"))
                    if (ref.contains("Animation"))
                        effect_refs[name].push_back(ref.at("Animation").at("name"));
        }
        std::set<std::string> visiting, visited;
        const auto visit_effect = [&](const auto &self, const std::string &name) -> void {
            if (visited.count(name))
                return;
            if (!c.effects.count(name)) {
                c.service("effect", name);
                return;
            }
            require(visiting.size() < 32 && visiting.insert(name).second,
                    "cyclic/deep authored effect reference: " + name);
            for (const auto &target : effect_refs[name])
                self(self, target);
            visiting.erase(name);
            visited.insert(name);
        };
        for (const auto &[name, bytes] : c.effects)
            visit_effect(visit_effect, name);
}

void collect_canned(Context &c, const MechDfn &dfn, zrdr::Node *animations,
                    const std::set<std::string> &omissions) {
        auto *canned = zrdr::find(const_cast<zrdr::Node *>(animations), "canned");
        for (const char *slot : {"eject", "jumpjets", "narc"}) {
            auto *body = zrdr::find(canned, slot);
            // Every mech can eject and can receive a NARC beacon, regardless
            // of its own loadout. Jet effects apply only to equipped configs.
            bool required = std::string(slot) == "eject" || std::string(slot) == "narc";
            for (const auto *config : dfn.configs->configs)
                required |= std::string(slot) == "jumpjets" && config->jump_jets() > 0;
            if (std::string_view(slot) == "narc" && omissions.count("narc_visual")) {
                require(!body, "NARC visual omission conflicts with canned effect");
                c.note("canned", slot, "explicitly omitted");
                continue;
            }
            require(body || !required, std::string("missing required canned effect ") + slot);
            if (!body)
                continue;
            require(body->type == zrdr::List && body->list[0].i > 1 &&
                        body->list[1].type == zrdr::String,
                    std::string("invalid canned effect ") + slot);
            if (zrdr::find(body, "ofs")) {
                float offset[3] = {};
                require(zrdr::get_vec3(body, "ofs", offset) && std::isfinite(offset[0]) &&
                            std::isfinite(offset[1]) && std::isfinite(offset[2]),
                        std::string("invalid canned effect offset ") + slot);
            }
            const std::string target = body->list[1].s;
            if (!c.effects.count(target))
                c.service("effect", target);
            if (const char *node = zrdr::get_string(body, "node"))
                if (c.collecting || !zcls::list_find_by_name(zcls::kAllNodes, node))
                    c.service("node", node);
            c.note("canned", slot, target);
        }
}

void collect_common(Context &c) {
        for (const char *sound :
             {"mech_engine",         "mech_engine_water", "mech_limp",
              "mech_jumpjet",        "mech_servo",        "mech_heat_warning",
              "mech_heat_warning1",  "mech_engine_up",    "mech_engine_down",
              "mech_lockon_warning", "mech_eject",        "mech_crouch",
              "mech_landing",        "mech_collide",      "mech_jumpjet_start",
              "mech_jumpjet_stop",   "radar_up",          "radar_down",
              "mech_falling",        "mech_fall",         "mech_shutdown_warning",
              "mech_shutdown",       "mech_shutdown_off", "mech_zoom"})
            c.service("sound", sound);
        for (const char *node :
             {"lleg_stub01.flt", "rleg_stub01.flt", "larm_stub01.flt", "rarm_stub01.flt"})
            c.service("node", node);
        for (const char *effect : {"mech_splash", "nuke_splash", "cpit_effects_explosion"})
            c.service("effect", effect);
}
void visuals(Context &c, const Json &manifest, const Tree &close, const Tree &distant) {
    std::set<int> seen;
    bool seen_cockpit = false;
    require(manifest.contains("visuals") && manifest["visuals"].is_array(),
            "missing HD visual bindings");
    for (const auto &v : manifest["visuals"]) {
        // One optional HD cockpit (contract 4, Cockpits). The pack check validates
        // its roles and marks; nothing here can decode it yet (issue 971), but
        // its files are read so admission counts them as traversed.
        if (v.at("kind") == "cockpit") {
            require(v.at("target") == "mech-model:" + c.model_name &&
                        v.value("needs_gameplay", false) == true && !seen_cockpit,
                    "complete source allows one own cockpit visual with needs_gameplay true");
            seen_cockpit = true;
            for (const auto &[role, path] : v.at("files").items())
                read(c.payload, path.get<std::string>(), 256 * 1024 * 1024);
            c.note("visual", "cockpit", "payload, roles and marks checked by the pack check");
            continue;
        }
        require(v.at("kind") == "model" && v.at("target") == "mech-model:" + c.model_name &&
                    v.at("needs_gameplay") == true && v.at("lod").is_number_integer(),
                "complete source requires own model visuals with needs_gameplay true");
        const int lod = v.at("lod");
        require((lod == 0 || lod == 1) && seen.insert(lod).second, "duplicate/invalid HD LOD");
        const auto &nodes = lod == 0 ? close.nodes : distant.nodes;
        const auto &files = v.at("files");
        const auto stream = [&](const std::string &key) {
            const std::string path = files.at(key);
            return std::istringstream(read(c.payload, path, 256 * 1024 * 1024), std::ios::binary);
        };
        auto mesh_stream = stream("mesh"), tex_stream = stream("textures");
        const auto mesh = platform::prepared::read_mesh(mesh_stream);
        require(mesh.version == 4 && !mesh.batches.empty(),
                "complete mech requires nonempty BWMESH4");
        platform::prepared::validate_mech_rig(mesh);
        const auto textures = platform::prepared::read_textures(tex_stream);
        platform::prepared::validate_bindings(mesh, textures);
        if (files.contains("emission")) {
            const std::string path = files.at("emission");
            std::istringstream emission_stream(read(c.payload, path, mw34::emission::maximum_bytes),
                                               std::ios::binary);
            platform::prepared::read_model_emission(emission_stream, mesh, textures);
        }
        if (files.contains("normals")) {
            auto normal_stream = stream("normals");
            platform::prepared::read_normals(normal_stream, textures);
        }
        for (const auto &ref : mesh.rig.references)
            require(nodes.count(ref.name),
                    "HD LOD " + std::to_string(lod) + ": missing reference control " + ref.name);
        std::map<const zcls::Node *, math::Mat> poses;
        for (const auto &ref : mesh.rig.references) {
            const auto expected =
                math::product(math::product(math::axis(), tree_pose(poses, nodes.at(ref.name))),
                              math::inverse(math::axis()));
            for (size_t i = 0; i < expected.size(); ++i)
                require(std::abs(expected[i] - ref.rest[i]) < .0001,
                        "HD LOD " + std::to_string(lod) +
                            ": reference rest differs from native control " + ref.name);
        }
        for (const auto &batch : mesh.batches)
            for (const auto &name : {batch.owner, batch.visibility, batch.placement_frame,
                                     batch.joint_frame, batch.anchor_control})
                require(name.empty() || nodes.count(name),
                        "HD LOD " + std::to_string(lod) + ": missing batch control " + name);
        c.note("visual", std::to_string(lod), "payload BWMESH4+BWTEX1, native readers");
    }
    require(seen.size() == 2, "complete mech requires HD LOD 0 and 1");
}
} // namespace

void mech_source_detail::check_stock_weapon_closure(
    const std::vector<std::string> &stock_roots, const std::vector<std::string> &services,
    const std::vector<std::string> &fitted, const StockWeaponFixture &fixture) {
    std::vector<std::string> notes;
    Context context;
    context.notes = &notes;
    context.stocks = stock_roots;
    context.services.insert(services.begin(), services.end());
    context.absent_services.insert(fixture.absent_services.begin(), fixture.absent_services.end());
    context.services.insert(fixture.absent_services.begin(), fixture.absent_services.end());
    context.stock_nodes["fixture"].insert(fixture.world_nodes.begin(), fixture.world_nodes.end());
    context.stock_effect_names.insert(fixture.animation_names.begin(), fixture.animation_names.end());
    context.stock_effects.try_emplace("fixture");
    for (const auto &name : fitted)
        context.weapon(name);
    require(context.used_services == context.services, "unused/untraversed stock service declaration");
}

namespace {
void safe_tree(const fs::path &root) {
    mech_donor_export_detail::validate_local_path(root, "inventory path");
}
void stock_archive_bounds(const fs::path &path) {
    std::ifstream footer(path, std::ios::binary | std::ios::ate);
    require(footer && footer.tellg() >= 8, "stock archive has no footer");
    footer.seekg(-8, std::ios::end);
    uint32_t version = 0, count = 0;
    footer.read(reinterpret_cast<char *>(&version), 4);
    footer.read(reinterpret_cast<char *>(&count), 4);
    require(footer && version == 1 && count <= 4096, "stock archive footer/member count limit");
    struct ArchiveLease {
        zutl_zar::Archive value{};
        ~ArchiveLease() { zutl_zar::destroy(value); }
    } archive;
    require(zutl_zar::open_resolved(archive.value, content_io::utf8(path)), "stock archive is corrupt");
    const auto end = zutl_zar::data_end(archive.value);
    std::set<std::string> names;
    for (int i = 0; i < archive.value.count; ++i) {
        const auto &entry = archive.value.entries[i];
        const auto nul = std::find(std::begin(entry.name), std::end(entry.name), '\0');
        require(nul != std::end(entry.name) && nul != std::begin(entry.name), "invalid stock member name");
        const auto name = std::string(std::begin(entry.name), nul);
        require(pack_relative_path_valid(zutl::host(name.c_str())) &&
                    names.insert(content_io::lower(name)).second, "unsafe or ambiguous stock member name");
        require(entry.start <= end && entry.length <= end - entry.start && entry.length <= 64u * 1024 * 1024,
                "stock archive member byte bounds");
    }
}
std::map<std::string, Json> inventory_files(const fs::path &source) {
    safe_tree(source);
    require(fs::is_directory(source), "inventory input must be a directory");
    std::map<std::string, Json> files;
    std::set<std::string> identities;
    uint64_t bytes = 0;
    size_t entries = 0;
    for (const auto &entry : fs::recursive_directory_iterator(source)) {
        require(++entries <= 4096 && !content_io::is_link(entry.path()), "inventory file/link limit");
        const auto path = entry.path().lexically_relative(source).generic_u8string();
        require(identities.insert(content_io::lower(path)).second, "ambiguous inventory path case");
        require(pack_relative_path_valid(path), "unsafe inventory input path");
        if (entry.is_directory()) {
            require(path == "payload" || path == "payload/mod" || path.rfind("payload/mod/", 0) == 0,
                    "unexpected inventory directory: " + path);
            continue;
        }
        require(entry.is_regular_file() && (path == "inventory-input.json" || path.rfind("payload/mod/", 0) == 0),
                "unexpected inventory file: " + path);
        bytes += entry.file_size();
        require(bytes <= 128ull * 1024 * 1024, "inventory input byte limit");
        require(files.emplace(path, digest_file(entry.path(), path)).second, "duplicate inventory path");
    }
    return files;
}
Json stock_inputs(const std::vector<std::string> &stocks) {
    Json inputs = Json::object();
    for (size_t i = 0; i < stocks.size(); ++i) {
        safe_tree(fs::u8path(stocks[i]));
        const auto resolved_stock = zutl::any_case(stocks[i], "");
        require(!resolved_stock.empty(), "missing stock root");
        const auto root = fs::u8path(resolved_stock);
        safe_tree(root);
        require(fs::is_directory(root), "missing stock root");
        const auto folder = fs::u8path(zutl::any_case(resolved_stock, "zbd"));
        safe_tree(folder);
        require(fs::is_directory(folder), "missing stock zbd directory");
        std::map<std::string, fs::path> candidates;
        std::set<std::string> identities;
        const auto candidate = [&](const fs::path &file) {
            const auto logical = content_io::utf8(file.lexically_relative(root));
            require(pack_relative_path_valid(logical) && content_io::metadata_file(root, logical),
                    "unsafe stock input: " + logical);
            require(candidates.size() < 4096 && identities.insert(content_io::lower(logical)).second,
                    "stock input count or ambiguous case limit");
            candidates.emplace(logical, file);
        };
        size_t count = 0;
        for (const auto &entry : fs::directory_iterator(folder)) {
            check_collection_time();
            require(++count <= 4096 && !content_io::is_link(entry.path()), "stock entry/link limit");
            const auto name = content_io::lower(entry.path().filename().string());
            if (entry.is_directory()) {
                const auto anim = zutl::any_case(content_io::utf8(entry.path()), "anim.zbd");
                if (!anim.empty()) {
                    candidate(fs::u8path(anim));
                    const auto gamez = zutl::any_case(content_io::utf8(entry.path()), "gamez.zbd");
                    require(!gamez.empty(), "stock animation world has no gamez.zbd");
                    candidate(fs::u8path(gamez));
                }
            } else if (name == "reader.zbd" || name == "motion.zbd" || name == "mechlib.zbd" || name == "rimage.zbd" ||
                       name == "image.zbd" || name == "sounds.zrd" || name == "weapons.zrd" ||
                       name == "soundsh.zbd" || name == "soundsm.zbd" || name == "soundsl.zbd") {
                candidate(entry.path());
            }
        }
        // Native WAV lookup permits subdirectories under both zbd and the root.
        // Snapshot them before reading, then compare the exact consumed bytes below.
        size_t entries = 0;
        for (fs::recursive_directory_iterator it(root), end; it != end; ++it) {
            check_collection_time();
            require(++entries <= 65536 && it.depth() < 64 && !content_io::is_link(it->path()),
                    "stock WAV traversal entry/depth/link limit");
            if (content_io::lower(content_io::utf8(it->path().extension())) != ".wav") continue;
            require(it->is_regular_file() && it->file_size() <= 64ull * 1024 * 1024,
                    "unsafe or oversized loose stock WAV");
            candidate(it->path());
        }
        for (const auto &[logical, file] : candidates) {
            const auto bank = content_io::lower(content_io::utf8(file.filename()));
            if (bank == "reader.zbd" || bank == "motion.zbd" || bank == "mechlib.zbd" || bank == "soundsh.zbd" ||
                bank == "soundsm.zbd" || bank == "soundsl.zbd")
                stock_archive_bounds(file);
            require(inputs.size() < 4096, "stock input count limit");
            inputs["root" + std::to_string(i) + ".input" + std::to_string(inputs.size())] = digest_file(file, logical);
        }
    }
    return inputs;
}
std::set<std::string> inventory_omissions(const Json &input) {
    const auto &entries = input.at("omissions");
    require(entries.is_array() && entries.size() <= 2, "omissions must be an array with size <= 2");
    std::set<std::string> result;
    for (const auto &entry : entries) {
        const auto name = identifier(entry);
        require((name == "narc_visual" || name == "chassis_voice") && result.insert(name).second,
                "unknown or duplicate omission");
    }
    return result;
}
zrdr::Node *source_definition(Context &c, std::string *path) {
    std::string why;
    const auto text = "zbd/dfn_" + c.roster + ".zrd";
    const auto typed = "zbd/reader/dfn_" + c.roster + ".zrd.json";
    const bool has_text = fs::exists(c.root / text), has_typed = fs::exists(c.root / typed);
    require(has_text != has_typed, "definition requires exactly one text or typed JSON source");
    *path = has_typed ? typed : text;
    const auto bytes = read(c.root, *path);
    if (has_typed) {
        document(bytes);
        auto *tree = zrdr::parse_json(bytes, &why);
        require(tree != nullptr, "definition failed native typed read: " + why);
        return tree;
    }
    zutl_zip::ScratchFile file(bytes.data(), bytes.size());
    require(file.file != nullptr, "cannot create definition stream");
    why = zrdr::text_error(file.file);
    require(why.empty(), "definition failed native text read: " + why);
    auto *tree = zrdr::parse_text(file.file);
    require(tree != nullptr, "definition failed native text read");
    return tree;
}
void inventory_voice(Context &c, const std::set<std::string> &omissions) {
    const auto voice = "mech_" + c.model_name;
    const auto share = c.shares.find("voice/model");
    if (omissions.count("chassis_voice")) {
        bool declared = false;
        for (const auto &sound : c.overlays.sounds) declared |= sound->name == voice;
        require(!declared && share == c.shares.end() && !c.stock_sounds.count(voice),
                "voice resource conflicts with chassis_voice omission");
        return;
    }
    const bool own = c.own_sound(voice, true);
    require(!(own && share != c.shares.end()), "both own and shared chassis voice");
    if (own) c.record("sound", voice, "own");
    else {
        const auto name = share == c.shares.end() ? voice : share->second.stock;
        require(c.stock_sound(name), "missing required chassis voice: " + name);
        c.record("sound", name, "stock");
    }
}
Json inventory_soils(Context &c) {
    auto result = Json::array();
    for (const char *kind : {"sound", "effect"})
        for (int i = 0; i < 11; ++i) {
            const std::string slot = soil_name(i);
            auto suffix = slot;
            suffix[0] = char(suffix[0] - 'a' + 'A');
            const auto own_name = c.model_name + suffix, fallback = "soil" + suffix;
            const bool own = std::string(kind) == "sound" ? c.own_sound(own_name, true) : c.effects.count(own_name) != 0;
            const bool found = own || (std::string(kind) == "sound" ? c.stock_sound(fallback) : c.stock_effect(fallback));
            if (!own && std::string(kind) == "effect")
                require(found || !c.stock_effect_names.count(content_io::lower(fallback)),
                        "soil effect exists with missing world nodes: " + fallback);
            const auto name = own ? own_name : fallback;
            std::string origin = found ? "stock" : "absent";
            if (own) origin = "own";
            result.push_back({{"kind", kind}, {"slot", slot}, {"source", origin}, {"name", name}});
        }
    return result;
}
} // namespace

std::string inventory_mech_source(const fs::path &source, const std::vector<std::string> &stocks,
                                  const fs::path &runtime) {
    CollectionTimeLease time_lease;
    require(zcls::node_live() == 0 && mech_count() == kBuiltinMechs,
            "inventory requires an idle isolated native process");
    require(stocks.size() == 1 && !stocks.front().empty(), "inventory requires exactly one selected stock root");
    const auto initial = inventory_files(source);
    const auto stock_before = stock_inputs(stocks);
    safe_tree(runtime);
    require(fs::is_regular_file(runtime), "runtime executable missing");
    const auto runtime_before = digest_file(runtime, runtime.filename().generic_u8string());
    patch12::FileVersionScope version_scope;
    CollectionLease registry_lease;
    DefinitionIoLease io_lease;
    struct RowLease { ~RowLease() { mech_rows_clear(); } } row_lease;
    std::set<fs::path> opened;
    struct ReadLease {
        std::set<fs::path> *saved = opened_files;
        ~ReadLease() { opened_files = saved; }
    } read_lease;
    opened_files = &opened;
    std::vector<std::string> notes;
    Context c;
    c.collecting = true;
    c.notes = &notes;
    c.stocks = stocks;
    const auto input = document(read(source, "inventory-input.json", 128 * 1024));
    shape(input, {"version", "roster", "model", "omissions"});
    require(input.at("version").is_number_integer() && input.at("version") == 1, "unsupported inventory input version");
    c.roster = identifier(input.at("roster"), 19);
    c.model_name = identifier(input.at("model"), 15);
    require(c.model_name.front() >= 'a' && c.model_name.front() <= 'z' &&
                c.model_name.find('-') == std::string::npos && c.model_name != "soil" && c.model_name != "icon",
            "invalid inventory model namespace");
    const auto omissions = inventory_omissions(input);
    c.root = source / "payload/mod";
    ModInfo info;
    reader_result(mod_parse(read(c.root, "mod.txt"), &info), "invalid mod.txt: ", info.error);
    require(info.mechs.size() == 1 && info.weapons.empty() && info.worlds.empty() && info.ia_worlds.empty() && info.campaigns.empty(),
            "inventory requires exactly one final mech row and no foreign gameplay rows");
    ModMech row;
    std::string why;
    reader_result(mech_row_parse(info.mechs.front(), &row, &why), "invalid mech row: ", why);
    require(row.name == c.roster && row.model == c.model_name && mech_index(c.model_name.c_str()) < 0,
            "inventory roster/model mismatch or stock namespace collision");
    require(mech_row_add(row, &why), why);
    StockReadScope mount(std::vector<std::string>{});
    zutl::mounts().stock_only = true;
    zutl::mounts().confined = true;
    zutl::mounts().read = {c.root.generic_u8string()};
    zutl::mounts().mods = zutl::mounts().read;
    if (fs::exists(c.root / kStockShareFile)) {
        read(c.root, kStockShareFile, 128 * 1024);
        const auto error = check_stock_shares(c.root, stocks);
        require(error.empty(), error);
        for (const auto &share : read_stock_shares(c.root)) {
            require(share.mech == c.roster, "foreign stock share");
            c.shares.emplace(share.kind + "/" + share.slot, share);
        }
    }
    if (fs::exists(c.root / kNamedOverlayFile)) {
        read(c.root, kNamedOverlayFile, 128 * 1024);
        c.overlays = load_named_overlays();
        require(!c.overlays.sounds.empty() || !c.overlays.images.empty(), "invalid named overlays");
    }
    c.reserve_stock_names();
    for (const auto &sound : c.overlays.sounds)
        require((c.model_resource(sound->name, true) || sound->name == "mech_" + c.model_name) && !c.stock_sounds.count(sound->name),
                "own sound conflicts with stock/global namespace: " + sound->name);
    for (const auto &image : c.overlays.images)
        require(image.name.rfind(c.model_name + "_", 0) == 0 && !c.stock_images.count(image.name),
                "own image conflicts with stock/global namespace: " + image.name);
    load_stock_worlds(c);
    std::string definition_path;
    auto *reader = source_definition(c, &definition_path);
    MechDfn dfn(mech_index(c.roster.c_str()), reader);
    definition_shapes(reader);
    require(read_dfn(dfn) && dfn.configs && !dfn.configs->configs.empty(), "definition has no usable configuration");
    auto *animations = zrdr::find(reader, "animations");
    if (omissions.count("narc_visual"))
        require(!zrdr::find(zrdr::find(animations, "canned"), "narc"),
                "NARC visual omission conflicts with canned effect");
    inventory_voice(c, omissions);
    load_own_effects(c);
    traverse_own_effects(c);
    for (const auto &[key, share] : c.shares)
        if (share.kind == "effect") {
            require(!c.effects.count(c.model_name + "_" + share.slot), "both own and shared mech effect: " + share.slot);
            c.service("effect", share.stock);
        }
    for (const auto *config : dfn.configs->configs)
        for (const auto *item : config->items)
            if (item->kind() == 1) c.weapon(weapon_name(item->id()));
    collect_canned(c, dfn, zrdr::find(reader, "animations"), omissions);
    collect_common(c);
    const auto soils = inventory_soils(c);
    require(c.used_sounds.size() == c.overlays.sounds.size() && c.used_images.size() == c.overlays.images.size(),
            "untraversed named overlay entry");
    Json own = Json::object();
    for (const auto &[path, evidence] : initial) {
        require(opened.count(fs::absolute(source / fs::u8path(path)).lexically_normal()),
                "unexpected or untraversed inventory input: " + path);
        if (path != "inventory-input.json" && path != "payload/mod/mod.txt" && path != "payload/mod/" + definition_path)
            own["resource" + std::to_string(own.size())] = evidence;
    }
    for (const auto &[name, consumed] : c.opened_stock_wavs) {
        bool matched = false;
        for (const auto &before : stock_before)
            if (content_io::lower(before.at("path").get<std::string>()) == name)
                matched = before.at("sha256") == consumed.at("sha256") &&
                          before.at("bytes") == consumed.at("bytes");
        require(matched, "loose stock WAV was not in the original inventory or changed during reading: " + name);
    }
    require(initial == inventory_files(source) && stock_before == stock_inputs(stocks) &&
                runtime_before == digest_file(runtime, runtime.filename().generic_u8string()),
            "inventory inputs changed during collection");
    c.deadline();
    auto worlds = Json::array();
    for (const auto &[world, defs] : c.stock_effects) worlds.push_back(world);
    return Json({{"version", 1}, {"roster", c.roster}, {"model", c.model_name}, {"omissions", input.at("omissions")},
                 {"definition", initial.at("payload/mod/" + definition_path)}, {"mod", initial.at("payload/mod/mod.txt")},
                 {"own_resources", own}, {"runtime", runtime_before}, {"stock_inputs", stock_before}, {"worlds", worlds},
                 {"stock_services", c.collected}, {"soils", soils}, {"failures", Json::array()}}).dump();
}

std::string check_mech_source(const fs::path &source, const std::vector<std::string> &stocks,
                              std::vector<std::string> *notes) {
    // This function is an isolated CLI tool, not callable during a running
    // mission: its native readers use the same process-local registries.
    std::vector<std::string> ignored;
    if (!notes)
        notes = &ignored;
    try {
        std::set<fs::path> opened;
        struct ReadLease {
            std::set<fs::path> *saved = opened_files;
            ~ReadLease() { opened_files = saved; }
        } read_lease;
        opened_files = &opened;
        require(zcls::node_live() == 0 && mech_count() == kBuiltinMechs,
                "complete checker requires an idle isolated native process");
        require(!stocks.empty() && !stocks.front().empty(), "an admitted stock root is required");
        zmod::reset_pool();
        Context c;
        c.notes = notes;
        c.stocks = stocks;
        c.recipe = document(read(source, "mech-source.json", 128 * 1024));
        std::set<std::string> omissions;
        if (c.recipe.contains("omissions")) {
            const auto &entries = c.recipe.at("omissions");
            require(entries.is_array() && entries.size() <= 2, "omissions must be an array with size <= 2");
            for (const auto &entry : entries) {
                require(entry.is_string(), "each omission entry must be a string");
                const std::string name = identifier(entry);
                require(name == "narc_visual" || name == "chassis_voice", "omission must be either 'narc_visual' or 'chassis_voice'");
                require(omissions.insert(name).second, "omissions must be unique");
            }
            shape(c.recipe, {"version", "roster", "model", "stock_services", "soils", "omissions"});
        } else {
            shape(c.recipe, {"version", "roster", "model", "stock_services", "soils"});
        }
        require(c.recipe["version"].is_number_integer() && c.recipe["version"] == 1,
                "unsupported mech source version");
        c.roster = identifier(c.recipe["roster"], 40);
        c.model_name = identifier(c.recipe["model"]);
        require(c.model_name != "soil", "model collides with the stock soil namespace");
        require(c.model_name != "icon", "model collides with the stock icon namespace");
        c.payload = source / "payload";
        const auto manifest = document(read(c.payload, "pack.json", 1024 * 1024));
        require(manifest.at("schema_version") == 3, "payload requires schema 3");
        const std::string gameplay = manifest.at("gameplay").at("root");
        require(pack_relative_path_valid(gameplay), "unsafe gameplay root");
        c.root = c.payload / fs::u8path(gameplay);
        // No opaque archive may smuggle stock payloads or hide another lookup
        // source from this check. Existing generic builds retain their formats.
        size_t entries = 0;
        for (const auto &entry : fs::recursive_directory_iterator(c.payload)) {
            require(++entries <= 65536 && !content_io::is_link(entry.path()),
                    "payload entry/link limit");
            if (!entry.is_regular_file())
                continue;
            const auto ext = content_io::lower(entry.path().extension().string());
            require(ext != ".zbd" && ext != ".zip" && ext != ".exe" && ext != ".dll" &&
                        ext != ".py",
                    "complete payload forbids opaque banks/executable recipes: " +
                        entry.path().filename().string());
        }
        ModInfo info;
        reader_result(mod_parse(read(c.root, "mod.txt"), &info), "invalid mod.txt: ", info.error);
        require(info.mechs.size() == 1, "complete source must declare exactly one mech row");
        ModMech row;
        std::string why;
        reader_result(mech_row_parse(info.mechs[0], &row, &why), "invalid mech row: ", why);
        require(row.name == c.roster && row.model == c.model_name,
                "recipe roster/model disagree with mech row");
        require(mech_index(row.name.c_str()) < 0 && mech_index(row.model.c_str()) < 0,
                "complete mech requires new roster and model identities");
        require(mech_row_add(row, &why), why);
        const int roster = mech_index(c.roster.c_str());
        StockReadScope scope(std::vector<std::string>{});
        zutl::mounts().stock_only = true;
        zutl::mounts().confined = true;
        zutl::mounts().read = {c.root.generic_u8string()};
        zutl::mounts().mods = zutl::mounts().read;
        const auto share_error = check_stock_shares(c.root, stocks);
        require(share_error.empty(), share_error);
        if (fs::exists(c.root / kStockShareFile))
            read(c.root, kStockShareFile, 128 * 1024);
        for (const auto &share : read_stock_shares(c.root)) {
            require(share.mech == c.roster, "foreign stock share");
            c.shares.emplace(share.kind + "/" + share.slot, share);
        }
        require(c.recipe["stock_services"].is_array() && c.recipe["stock_services"].size() <= 256,
                "stock_services must be a bounded array");
        for (const auto &entry : c.recipe["stock_services"]) {
            shape(entry, {"kind", "name", "source"});
            const auto kind = identifier(entry["kind"]);
            require(entry["name"].is_string(), "stock service name must be text");
            const std::string name = entry["name"];
            require(!name.empty() && name.size() <= 63 && name.find("..") == std::string::npos &&
                        name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") ==
                            std::string::npos,
                    "unsafe stock service name");
            require(kind == "sound" || kind == "effect" || kind == "node" || kind == "weapon" ||
                        kind == "model-animation",
                    "unsupported stock service kind");
            require(c.services.insert(kind + "/" + name).second, "duplicate stock service");
            const auto origin = identifier(entry["source"]);
            if (kind == "model-animation")
                require(origin == "absent", "model-animation must declare an absent stock flyout");
            else
                require(origin == "stock" || (origin == "absent" && kind == "sound"),
                        "only optional native sounds or flyout model animations may be absent");
            if (origin == "absent")
                c.absent_services.insert(kind + "/" + name);
        }
        if (fs::exists(c.root / kNamedOverlayFile))
            read(c.root, kNamedOverlayFile, 128 * 1024);
        c.overlays = load_named_overlays();
        if (fs::exists(c.root / kNamedOverlayFile))
            require(!c.overlays.sounds.empty() || !c.overlays.images.empty(),
                    "invalid named overlays");
        c.reserve_stock_names();
        for (const auto &sound : c.overlays.sounds)
            require(
                (c.model_resource(sound->name, true) || sound->name == "mech_" + c.model_name) &&
                    !c.stock_sounds.count(sound->name),
                "complete source cannot replace another mech/global sound: " + sound->name);
        for (const auto &image : c.overlays.images) {
            bool icon = false;
            for (const char *colour : {"red", "green", "yellow", "grey"})
                icon |= image.name == "icon_" + c.roster + "_" + colour;
            const bool own_image =
                image.name.rfind(c.model_name + "_", 0) == 0 && image.name.rfind("icon_", 0) != 0;
            require((own_image || icon) && !c.stock_images.count(content_io::lower(image.name)),
                    "complete source cannot replace another mech/global image: " + image.name);
        }
        load_stock_worlds(c);
        const auto materials_text = read(c.root, "zbd/mechlib/materials.json");
        const auto materials_json = document(materials_text);
        std::vector<uint8_t> material_bytes;
        reader_result(zcls::mechlib_materials_from_json(materials_text, &material_bytes, &why),
                      "materials: ", why);
        std::vector<uint32_t> materials(materials_json.size());
        std::iota(materials.begin(), materials.end(), 0);
        for (const auto &mat : materials_json)
            if (mat.contains("Textured"))
                require(c.own_image(mat.at("Textured").at("texture_name")),
                        "material requires an own named image");
        auto close = model(c.root, "zbd/mechlib/mech_" + c.model_name + ".flt.json", materials);
        auto distant = model(c.root, "zbd/mechlib/mech_" + c.model_name + "_1.flt.json", materials);
        // The cockpit is the mech's own tree or a borrowed stock one, never both
        // (resource refuses both and neither).
        const std::string cockpit_name = "mech_" + c.model_name + "_hud";
        c.resource("cockpit", "hud", cockpit_name, close->nodes);
        const auto cockpit_share = c.shares.find("cockpit/hud");
        const bool own_cockpit = cockpit_share == c.shares.end();
        auto cockpit = own_cockpit
                           ? model(c.root, "zbd/mechlib/" + cockpit_name + ".flt.json", materials)
                           : stock_cockpit(c.stocks, cockpit_share->second.stock);
        rig(*close, "LOD 0", false);
        rig(*distant, "LOD 1", true);
        visuals(c, manifest, *close, *distant);
        const std::string definition_path = "zbd/dfn_" + c.roster + ".zrd";
        const std::string definition_json = "zbd/reader/dfn_" + c.roster + ".zrd.json";
        zrdr::Node *reader = nullptr;
        require(!(fs::exists(c.root / definition_path) && fs::exists(c.root / definition_json)),
                "definition has ambiguous text and JSON sources");
        if (fs::exists(c.root / definition_json))
            reader = zrdr::parse_json(read(c.root, definition_json), &why);
        else {
            const auto bytes = read(c.root, definition_path);
            zutl_zip::ScratchFile file(bytes.data(), bytes.size());
            require(file.file != nullptr, "cannot create definition stream");
            why = zrdr::text_error(file.file);
            if (why.empty())
                reader = zrdr::parse_text(file.file);
        }
        require(reader != nullptr, "definition failed native read: " + why);
        DefinitionIoLease definition_io;
        MechDfn dfn(roster, reader);
        definition_shapes(reader);
        require(read_dfn(dfn) && dfn.configs && !dfn.configs->configs.empty(),
                "definition has no usable configuration");
        const auto *cage = zrdr::get_string(zrdr::find(reader, "hud"), "cage");
        require(cage && cockpit->nodes.count(cage),
                "definition HUD cage is missing from the cockpit");
        // A borrowed cockpit keeps the stock mech's eye, so only an own cockpit
        // needs one of its own.
        if (own_cockpit)
            cockpit_eye(reader, *cockpit);
        for (const auto *fp : *dfn.firepoints) {
            require(fp && fp->name, "invalid firepoint part");
            const std::string_view logical_name = part_name(fp->part);
            // Side-torso slots share the native torso object in part_by_id.
            const std::string physical_name =
                logical_name == "ltorso" || logical_name == "rtorso" ? "torso"
                                                                  : std::string(logical_name);
            require(parents.count(physical_name), "invalid firepoint part");
            require(std::isfinite(fp->radius) && fp->radius >= 0 && std::isfinite(fp->share) &&
                        fp->share >= 0,
                    std::string(fp->name) + ": invalid firepoint radius/share");
            for (const auto *tree : {close.get(), distant.get()}) {
                const auto found = tree->nodes.find(fp->name);
                require(found != tree->nodes.end(),
                        std::string("both LODs require firepoint ") + fp->name);
                const auto *node = found->second;
                const auto *part = tree->nodes.at(physical_name);
                while (node != part && node->parent_count() == 1)
                    node = node->parents[0];
                require(node == part, std::string("firepoint has wrong parent part: ") + fp->name);
            }
        }
        struct DefinitionLease {
            int roster;
            MechDfn *saved;
            ~DefinitionLease() {
                mech_dfn_slot(roster) = saved;
                set_weapon_lab(nullptr);
                lab_values = nullptr;
            }
        } lease{roster, mech_dfn_slot(roster)};
        mech_dfn_slot(roster) = &dfn;
        for (const auto *config : dfn.configs->configs)
            for (const auto *item : config->items)
                if (item->kind() == 1)
                    c.weapon(weapon_name(item->id()));
        lab_values = &c.weapons;
        set_weapon_lab([](const char *name) -> const WeaponLab * {
            const auto found = lab_values->find(content_io::lower(name));
            if (found == lab_values->end() || !has_lab_mass(found->second))
                return nullptr;
            return &found->second;
        });
        for (auto *config : dfn.configs->configs) {
            config->recount();
            require(config->validate(false),
                    "configuration fails native mass, armor, slots or equipment validation");
            require(config->weapon_count() > 0 && engine_rating({config->engine, config->xl}) > 0,
                    "configuration needs an engine and usable weapons");
            for (const auto *item : config->items)
                if (item->kind() == 1) {
                    require(item->part >= 0 && size_t(item->part) < dfn.firepoints->size(),
                            "invalid weapon firepoint assignment");
                    if (weapon_uses_ammo(item->id())) {
                        int64_t rounds = 0;
                        for (const auto *ammo : config->items)
                            if (ammo->kind() == 2 && ammo->id() == item->id())
                                rounds += ammo->count;
                        require(rounds > 0,
                                "configuration has an ammunition weapon with no usable ammo");
                    }
                }
        }
        if (dfn.skins) {
            const auto check_skin_image = [&](const SkinEntry &entry) {
                require(entry.name && entry.alt && c.own_image(entry.name) && c.own_image(entry.alt),
                        "skin texture missing from payload");
            };
            for (const auto *skin : dfn.skins->skins)
                for (const auto *entry : skin->entries)
                    check_skin_image(*entry);
            if (const auto *damage = dfn.skins->damage)
                for (const auto *entry : damage->entries)
                    if (entry->name || entry->alt)
                        check_skin_image(*entry);
        }
        const auto *animations = zrdr::find(reader, "animations");
        auto *motion_node = zrdr::find(const_cast<zrdr::Node *>(animations), "motion");
        // Match load_animations' native defaults and forced bounds before
        // checking the overlaps consumed by the gait blender.
        std::map<std::string, std::pair<float, float>> bounds = {
            {"stand", {0, .01f}},   {"step", {0, .04f}}, {"walk", {.02f, .45f}},
            {"trot", {.41f, .85f}}, {"run", {.75f, 1}},  {"limp", {0, 1}}};
        for (const char *gait : {"stand", "step", "walk", "trot", "run", "limp"}) {
            auto *block = zrdr::find(motion_node, gait);
            const char *override_name = zrdr::get_string(block, "anim");
            const auto name =
                override_name ? std::string(override_name) : c.model_name + "_" + gait;
            c.motion_name(name);
            auto animation = own_motion(c.root, name, close->nodes);
            motion(*animation, distant->nodes, name);
            float transition[2] = {bounds.at(gait).first, bounds.at(gait).second};
            if (zrdr::get_vec2(block, "trans", transition))
                require(std::isfinite(transition[0]) && std::isfinite(transition[1]) &&
                            transition[0] <= transition[1] && transition[0] >= 0 &&
                            transition[1] <= 1,
                        "invalid gait transition");
            else
                require(!zrdr::find(block, "trans"), "gait transition must contain two numbers");
            bounds[gait] = {transition[0], transition[1]};
            if (std::string(gait) != "stand" && std::string(gait) != "step") {
                const auto *hip = animation->hip_part;
                const auto last = (animation->frame_count - 1) * 3;
                require(std::abs(hip->translations[last + 2] - hip->translations[2]) >= 1,
                        name + ": moving gait has no native root stride");
            }
            animation->init(std::string(gait) == "stand" || std::string(gait) == "step" ? 0 : 10,
                            60);
            require(std::isfinite(animation->footfalls()), name + ": invalid footfalls");
            c.note("gait", name, "payload");
        }
        bounds["stand"].second = .01f;
        bounds["step"] = {0, .05f};
        bounds["walk"].first = .02f;
        const std::vector<std::string> blended = {"stand", "step", "walk", "trot", "run"};
        for (size_t i = 0; i < blended.size(); ++i) {
            const auto [lo, hi] = bounds.at(blended[i]);
            require(lo < hi, blended[i] + ": empty native gait transition");
            require(i + 1 == blended.size() || hi > bounds.at(blended[i + 1]).first,
                    blended[i] + ": native gait transition does not overlap next gait");
        }
        for (const char *slot :
             {"fallf", "fallb", "landf", "landb", "getupf", "getupb", "collapser"})
            c.resource("motion", slot, c.model_name + "_" + slot, close->nodes, &distant->nodes);
        // Compile every authored effect and verify every named node using the
        // same world fixup check. Authored effect nodes must be local too.
        for (const auto *tree : {close.get(), distant.get(), cockpit.get()})
            for (const auto &[name, node] : tree->nodes)
                zcls::node_unlist(node); // Mechlib trees do not exist at world animation binding.
        load_own_effects(c);
        traverse_own_effects(c);
        collect_canned(c, dfn, const_cast<zrdr::Node *>(animations), omissions);
        const std::vector<std::string> deaths = {
            "disable",  "destroy",      "fwd_disable",   "back_disable",   "mdisable",
            "mdestroy", "fwd_mdisable", "back_mdisable", "landing_effects"};
        for (const auto &slot : deaths)
            c.resource("effect", slot, c.model_name + "_" + slot, close->nodes);
        for (const char *part : {"lthigh", "rthigh", "larm", "rarm"})
            for (const char *use : {"destroy", "detach", "stub", "mdestroy", "mdetach", "mstub"}) {
                const auto slot = std::string(part) + "_" + use;
                c.resource("effect", slot, c.model_name + "_" + slot, close->nodes);
            }
        const auto voice = "mech_" + c.model_name;
        if (omissions.count("chassis_voice")) {
            require(!c.own_sound(voice, true), "own voice overlay conflicts with chassis_voice omission");
            require(!c.shares.count("voice/model"), "shared voice overlay conflicts with chassis_voice omission");
            require(!c.stock_sounds.count(voice), "stock voice sound conflicts with chassis_voice omission");
            c.note("voice.model", voice, "explicitly omitted");
        } else {
            c.resource("voice", "model", voice, close->nodes);
        }
        for (const char *colour : {"red", "green", "yellow", "grey"})
            c.resource("icon", colour, "icon_" + c.roster + "_" + colour, close->nodes);
        collect_common(c);
        // Exact soil outcomes, independently for sound and footprint. No broad
        // allow_missing flag; an absent stock fallback must actually be absent.
        require(c.recipe["soils"].is_array() && c.recipe["soils"].size() == 22,
                "declare all 22 soil outcomes");
        std::set<std::string> soil_seen;
        for (const auto &entry : c.recipe["soils"]) {
            shape(entry, {"kind", "slot", "source"});
            const auto kind = identifier(entry["kind"]), slot = identifier(entry["slot"]),
                       origin = identifier(entry["source"]);
            require(kind == "sound" || kind == "effect", "invalid soil kind");
            bool known = false;
            for (int i = 0; i < 11; ++i)
                known |= slot == soil_name(i);
            require(known && soil_seen.insert(kind + "/" + slot).second,
                    "unknown/duplicate soil slot");
            auto suffix = slot;
            suffix[0] = char(suffix[0] - 'a' + 'A');
            const auto own_name = c.model_name + suffix, fallback = "soil" + suffix;
            const bool own =
                kind == "sound" ? c.own_sound(own_name, true) : c.effects.count(own_name) != 0;
            if (origin == "own")
                require(own, "missing own soil " + kind + "/" + own_name);
            else {
                require(!own && (origin == "stock" || origin == "absent"),
                        "ambiguous soil outcome");
                const bool available =
                    kind == "sound" ? c.stock_sound(fallback) : c.stock_effect(fallback);
                require(available == (origin == "stock"),
                        "soil " + kind + "/" + fallback +
                            ": declared outcome differs from admitted stock");
            }
            c.note("soil." + kind, slot, origin == "own" ? "payload" : origin + " " + fallback);
        }
        require(c.used_services == c.services, "unused/untraversed stock service declaration");
        require(c.used_sounds.size() == c.overlays.sounds.size() &&
                    c.used_images.size() == c.overlays.images.size(),
                "unreferenced named overlay entry");
        read(c.payload, "LICENSE.txt", 1024 * 1024);
        for (const auto &entry : fs::recursive_directory_iterator(c.payload))
            if (entry.is_regular_file())
                require(opened.count(fs::absolute(entry.path()).lexically_normal()),
                        "untraversed payload file would hide a dependency: " +
                            fs::relative(entry.path(), c.payload).generic_u8string());
        return {};
    } catch (const std::exception &error) {
        return error.what();
    }
}
} // namespace mech3
