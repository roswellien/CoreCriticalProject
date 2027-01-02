#include "prepared_models.hpp"
#include "live_hierarchy.hpp"
#include "prepared_model_nodes.hpp"
#include "render_worker.hpp"

#include "gamez/zclass/cls_data.h"
#include "gamez/zmodel/gmod_const.h"
#include "renderer/donor_retarget.hpp"
#include "renderer/sun_lighting.hpp"
#include "platform/sha256.hpp"
#include "platform/prepared_skins.h"
#include "platform/prepared_pack_visuals.h"
#include "frontend/sdl/log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string_view>

namespace cc_mw3_re {
namespace {
namespace math = mw34::donor;
using platform::prepared::Batch;
using platform::prepared::Matrix;
using zcls::Node;

using prepared_nodes::from_native;
using prepared_nodes::mech_asset_key;
using prepared_nodes::source_root;

std::ifstream open(const std::string &path) {
    std::ifstream input(std::filesystem::u8path(path), std::ios::binary);
    if (!input)
        throw std::runtime_error("Cannot open prepared visual payload: " + path);
    return input;
}

std::pair<std::string, std::shared_ptr<std::istream>>
read_bounded_mesh_payload(const std::string &path) {
    constexpr std::uint64_t kMaxMeshBytes = 512ULL * 1024 * 1024;
    auto input = open(path);
    platform::integrity::Sha256 sha;
    std::string bytes;
    std::array<char, 64 * 1024> buffer{};
    std::uint64_t total = 0;
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = input.gcount();
        if (got > 0) {
            const auto chunk = static_cast<std::uint64_t>(got);
            if (chunk > kMaxMeshBytes - total)
                throw std::runtime_error("Prepared visuals: invalid payload size");
            total += chunk;
            sha.update(buffer.data(), static_cast<std::size_t>(got));
            bytes.append(buffer.data(), static_cast<std::size_t>(got));
        }
    }
    if (input.bad() || (!input.eof() && input.fail()))
        throw std::runtime_error("Cannot read prepared visual payload: " + path);
    return {sha.hex(), std::make_shared<std::istringstream>(std::move(bytes), std::ios::binary)};
}

bool validate_thor_lod_layout(const platform::prepared::Mesh &mesh, bool distance_lod) {
    if (mesh.version != 6)
        return false;
    const auto &weapon_indices = distance_lod ? thor_socket::kFarWeaponBatchIndices
                                              : thor_socket::kCloseWeaponBatchIndices;
    const std::size_t required_count =
        std::max({thor_socket::kForearmBatchIndex, weapon_indices[0], weapon_indices[1]}) + 1;
    if (mesh.batches.size() < required_count)
        return false;
    for (std::size_t i = 0; i < mesh.batches.size(); ++i) {
        const auto &batch = mesh.batches[i];
        const bool is_bound_lhand =
            i == thor_socket::kForearmBatchIndex || i == weapon_indices[0] || i == weapon_indices[1];
        if (is_bound_lhand) {
            if (batch.owner != "lhand" || batch.visibility != "lhand")
                return false;
        } else {
            if (batch.owner == "lhand" || batch.visibility == "lhand")
                return false;
        }
    }
    if (mesh.batches[thor_socket::kForearmBatchIndex].vertices.empty())
        return false;
    return mesh.batches[weapon_indices[0]].vertices.size() == thor_socket::kWeaponBatchVertexCounts[0] &&
           mesh.batches[weapon_indices[1]].vertices.size() == thor_socket::kWeaponBatchVertexCounts[1];
}

bool node_is_active_and_healthy(const Node *node) {
    constexpr std::uint32_t kNodeActiveFlag = 4u;
    if (!node || (node->flags() & kNodeActiveFlag) == 0 || !node->data)
        return false;
    const auto cls = node->cls();
    if (cls != 5 && cls != 6)
        return false;
    if (std::strcmp(node->name(), "destroyed") == 0)
        return false;
    if (cls == 5) {
        const auto *object = static_cast<const zcls::Object3d *>(node->data);
        if ((object->get<std::uint32_t>(0) & 2u) != 0 && !(object->get<float>(4) > 0.f))
            return false;
    }
    if (node->fixture_life != 0) {
        const auto proof = zcls::fixture_source_proof(node->fixture_life);
        if (!proof || !proof->active || proof->destroyed_path || proof->destroyed_branch)
            return false;
    }
    return true;
}

bool has_active_ancestry_to_root(const Node *node, const Node *root) {
    if (!node || !root)
        return false;
    const Node *current = node;
    for (unsigned depth = 0; depth < 64; ++depth) {
        if (!node_is_active_and_healthy(current))
            return false;
        if (current == root)
            return true;
        if (current->parent_count() != 1 || !current->parents || !current->parents[0] ||
            current->parents[0]->source_asset != root->source_asset)
            return false;
        current = current->parents[0];
    }
    return false;
}

// Preserves caller floating-point control and sticky exception flags across
// read-only observation paths that may touch broken live poses.
struct ScopedFloatState {
    std::fenv_t env{};
    bool has_env{};
#if defined(__SSE__) || defined(_M_X64)
    unsigned mxcsr{};
#endif

    ScopedFloatState() noexcept : has_env(std::fegetenv(&env) == 0) {
#if defined(__SSE__) || defined(_M_X64)
        mxcsr = _mm_getcsr();
#endif
    }

    ~ScopedFloatState() noexcept {
        if (has_env)
            std::fesetenv(&env);
#if defined(__SSE__) || defined(_M_X64)
        _mm_setcsr(mxcsr);
#endif
    }

    ScopedFloatState(const ScopedFloatState &) = delete;
    ScopedFloatState &operator=(const ScopedFloatState &) = delete;
};

using live_hierarchy::Hierarchy;
using live_hierarchy::Poses;
using live_hierarchy::source_node_name;

// A version 4 pack solves one pose from all of its mech's parts, undoing the
// transforms of many. One part scaled flat leaves no pose to solve (#1203).
bool has_flattened_part(const Hierarchy &live) {
    return std::any_of(live.poses.begin(), live.poses.end(), [](const auto &pose) {
        return mw34::sun::is_flattened(pose.second);
    });
}

std::array<float, 2> orion_guard_weights(const Hierarchy &live, const mw34::orion_guard::Fit &fit) {
    const auto hip = live.targets.find("hip");
    if (hip == live.targets.end())
        return {};
    const std::array<const char *, 2> names{"lthigh", "rthigh"};
    mw34::orion_guard::PoseKey key{};
    for (size_t side = 0; side < names.size(); ++side) {
        const auto thigh = live.targets.find(names[side]);
        if (thigh == live.targets.end() || thigh->second->cls() != 5 ||
            thigh->second->parent_count() != 1 || thigh->second->parents[0] != hip->second)
            return {}; // Detached or destroyed legs cannot inform the stock pose fit.
        const auto transform = live_hierarchy::object_transform(*thigh->second).matrix();
        for (size_t axis = 0; axis < 12; ++axis)
            key[side * 12 + axis] = static_cast<float>(transform[axis] * (axis % 4 == 3 ? 0.5 : 1.0));
    }
    return mw34::orion_guard::weights(fit, key);
}

void shift_orion_guard(Matrix &matrix, const std::array<float, 3> &shift, float weight) {
    for (size_t row = 0; row < 3; ++row)
        for (size_t col = 0; col < 3; ++col)
            matrix[row * 4 + 3] += matrix[row * 4 + col] * shift[col] * weight;
}

std::runtime_error binding_error(const Node &root, const std::string &name, size_t index,
                                 const char *field, const std::string &reason) {
    // Build context only on failure; ordinary draws keep the existing bounded name lookups.
    const auto role = field ? "batch " + std::to_string(index) + "." + field
                            : "donor reference " + std::to_string(index);
    return std::runtime_error("Prepared source " + root.source_asset->name + " [" + role +
                              "]: " + name + " (" + reason + ")");
}

void require_batch_source(const Node &root, const std::string &name, size_t index,
                          const char *field) {
    if (name.empty())
        return;
    const auto found = root.source_asset->nodes.find(name);
    if (found == root.source_asset->nodes.end())
        throw binding_error(root, name, index, field, "absent");
    if (found->second != 1)
        throw binding_error(root, name, index, field, "count " + std::to_string(found->second));
}

bool batch_frames_present(const Batch &batch, const Poses &poses) {
    for (const auto *name : {&batch.owner, &batch.visibility, &batch.placement_frame,
                             &batch.joint_frame, &batch.anchor_control})
        if (!name->empty() && !poses.count(*name))
            return false;
    return true;
}

Matrix placed(const Matrix &root, const Poses &poses, const Batch &batch) {
    Matrix result = math::product(root, poses.at(batch.owner));
    auto offset = [&](const std::string &frame, const std::array<float, 3> &amount) {
        if (frame.empty())
            return;
        const auto reference = math::product(root, poses.at(frame));
        for (unsigned row = 0; row < 3; ++row)
            for (unsigned col = 0; col < 3; ++col)
                result[row * 4 + 3] += reference[row * 4 + col] * amount[col];
    };
    offset(batch.placement_frame, batch.placement_offset);
    offset(batch.joint_frame, batch.joint_offset);
    if (!batch.anchor_control.empty()) {
        const auto parent = math::product(root, poses.at(batch.placement_frame));
        const auto anchor = math::product(root, poses.at(batch.anchor_control));
        const auto desired = math::point(
            parent, {batch.anchor_position[0], batch.anchor_position[1], batch.anchor_position[2]});
        for (unsigned row = 0; row < 3; ++row)
            result[row * 4 + 3] += desired[row] - anchor[row * 4 + 3];
    }
    return result;
}

math::Pose donor_pose(const math::Rig &rig, const Poses &poses) {
    const auto axis = math::axis(), inverse_axis = math::inverse(axis);
    Poses display;
    for (const auto &[name, matrix] : poses)
        if (rig.reference.count(name))
            display.emplace(name, math::product(math::product(axis, matrix), inverse_axis));
    // Detached controls are reconstructed only for the visual solver. Actual
    // visibility still comes from native draws; no reconstructed control is
    // emitted.
    for (const auto &[name, reference] : rig.reference)
        if (!display.count(name)) {
            const std::string side = name.front() == 'l' ? "l" : name.front() == 'r' ? "r" : "";
            std::string ancestor = "torso";
            if (!side.empty()) {
                if (name.rfind(side + "toe", 0) == 0)
                    ancestor = side + "foot";
                else if (name == side + "hand")
                    ancestor = side + "arm";
                else if (name == side + "foot")
                    ancestor = side + "calf";
                else if (name == side + "calf")
                    ancestor = side + "thigh";
                else if (name == side + "thigh")
                    ancestor = "hip";
            }
            if (!display.count(ancestor))
                ancestor = "torso";
            if (!display.count(ancestor) || !rig.reference.count(ancestor))
                throw std::runtime_error("Prepared donor rig has no surviving torso frame");
            display.emplace(name,
                            math::product(math::product(display.at(ancestor),
                                                        math::inverse(rig.reference.at(ancestor))),
                                          reference));
        }
    const double gait = rig.source_joint_pose ? 0.0 : math::locomotion(rig, display);
    return math::retarget(rig, display, gait);
}

} // namespace

std::optional<Matrix> original_headlight_socket(const platform::ModelDrawContext &context,
                                                const std::string &attachment,
                                                std::vector<std::uintptr_t> *ancestry) {
    if (ancestry)
        ancestry->clear();
    const auto *node = static_cast<const Node *>(context.node);
    if (!node || !node->source_asset || !context.model_to_world || !context.ordinary ||
        context.morphing || context.overlay || context.opacity != 1 || attachment.empty())
        return std::nullopt;
    const auto *root = source_root(node);
    if (!root)
        return std::nullopt;
    const auto live = live_hierarchy::build(root);
    const auto socket = live.poses.find(attachment);
    if (socket == live.poses.end())
        return std::nullopt;
    if (ancestry) {
        const auto it = live.targets.find(attachment);
        if (it != live.targets.end()) {
            const Node *curr = it->second;
            std::set<const Node *> seen;
            while (curr && seen.insert(curr).second) {
                ancestry->push_back(reinterpret_cast<std::uintptr_t>(curr));
                if (curr == root || curr->parent_count() != 1 ||
                    curr->parents[0]->source_asset != root->source_asset)
                    break;
                curr = curr->parents[0];
            }
        }
    }
    // The socket is found by undoing this part's own transform, which cannot
    // be done for a part scaled flat (#1203).
    const auto &part = live.nodes.at(node);
    if (mw34::sun::is_flattened(part)) {
        if (ancestry)
            ancestry->clear();
        return std::nullopt;
    }
    const auto root_world =
        math::product(from_native(context.model_to_world), math::inverse(part));
    return math::product(root_world, socket->second);
}

LoadedSurfaceMaterials load_surface_materials(
    const platform::prepared::Mesh &mesh, const platform::prepared::Textures &textures,
    const platform::prepared::Normals &normals, std::istream &input, std::uint64_t sidecar_bytes,
    const std::string &expected_asset_id, const std::string &source_sha,
    const std::string &sidecar_sha,
    const std::shared_ptr<mw34::materials::SurfaceDecodedBudget> &budget) {
    if (sidecar_bytes < 32 || sidecar_bytes > mw34::materials::max_surface_sidecar_bytes)
        throw std::runtime_error("Prepared height sidecar byte budget exceeded");
    std::vector<std::string> batch_materials;
    batch_materials.reserve(mesh.batches.size());
    for (std::size_t b = 0; b < mesh.batches.size(); ++b) {
        if (b < textures.bindings.size()) {
            const auto img_idx = textures.bindings[b];
            if (img_idx < textures.images.size())
                batch_materials.push_back(textures.images[img_idx].name);
            else
                batch_materials.push_back({});
        } else {
            batch_materials.push_back({});
        }
    }
    const uint64_t uv_hash =
        mw34::materials::compute_mesh_uv_hash(mesh.batches, 0, mesh.batches.size());
    LoadedSurfaceMaterials loaded;
    loaded.pack = std::make_shared<mw34::materials::SurfaceMaterialPack>(
        mw34::materials::read_surface_materials(input, expected_asset_id, uv_hash, batch_materials,
                                                sidecar_bytes,
                                                mw34::materials::max_surface_sidecar_bytes, budget));
    loaded.height_bindings.resize(mesh.batches.size());
    for (std::size_t b = 0; b < mesh.batches.size(); ++b) {
        if (normals.bindings.empty() || normals.bindings[b] == platform::prepared::no_normal)
            continue; // Metadata-only and normal-Off remain compatible.
        const auto &image = textures.images.at(textures.bindings[b]);
        const auto &normal_image = normals.images.at(normals.bindings[b]);
        const mw34::materials::SurfaceKey albedo{
            image.width, image.height, 1,
            mw34::materials::normal_hash(image.pixels.data(), image.pixels.size() * 2)};
        loaded.height_bindings[b] = mw34::materials::resolve_height_binding(
            loaded.pack, b, source_sha, sidecar_sha, albedo, normal_image.width,
            normal_image.height, normal_image.hash);
    }
    return loaded;
}

sdlfe::CoreCriticalAssets sanitize_prepared_assets(sdlfe::CoreCriticalAssets assets) {
    if (assets.models.empty() && assets.cockpits.empty()) {
        assets.lighting = "off";
        assets.normals.clear();
    }
    return assets;
}

void PreparedModels::reset_poses() const {
    for (const auto &model : models_)
        model.pose.reset();
    hierarchies_->start_scene();
}

PreparedModels::LoadedAssets PreparedModels::loaded_assets() const {
    LoadedAssets result;
    result.lods = models_.size();
    for (const auto& model : models_) {
        result.pack_lods += !model.pack.empty();
        result.normals += !model.normals->images.empty();
        result.materials += bool(model.surface_materials);
        result.skins += model.skins.size();
    }
    result.cockpits = cockpits_.size();
    return result;
}

PreparedModels::PreparedModels(const sdlfe::CoreCriticalAssets &options,
                               const std::vector<PreparedMaterialBinding> &materials) {
    if (!options.textures.empty()) {
        auto input = open(options.textures);
        named_ = platform::prepared::read_textures(input);
    }
    surface_budget_ = options.environment && options.environment->surface_budget
                          ? options.environment->surface_budget
                          : std::make_shared<mw34::materials::SurfaceDecodedBudget>();
    if (options.environment) {
        for (const auto &[region, targets] : options.environment->material_targets)
            for (const auto &target : targets)
                if (target.pack && (!target.pack->decoded_reservation ||
                                    target.pack->decoded_reservation->budget() != surface_budget_))
                    throw std::runtime_error("Foreign decoded target ownership domain");
    }
    select(options, materials);
}

void PreparedModels::select(const sdlfe::CoreCriticalAssets &options,
                            const std::vector<PreparedMaterialBinding> &materials) {
    // Cached skins are found by their pack admission's address, which the kept models give up.
    clear_skin_cache();
    hierarchies_->clear();
    std::move(models_.begin(), models_.end(), std::back_inserter(unselected_));
    models_.clear();
    // Growing would copy the models already chosen, and so change their addresses.
    models_.reserve(options.models.size());
    std::set<std::string> selected;
    std::map<std::pair<std::string, std::string>, std::string> normals;
    std::map<std::pair<std::string, std::string>, std::string> surface_materials;
    for (const auto &binding : materials)
        if (!surface_materials.emplace(std::make_pair(binding.chassis, binding.lod), binding.path)
                 .second)
            throw std::runtime_error("Duplicate prepared surface-material selection");
    for (const auto &binding : options.normals)
        if (!normals.emplace(std::make_pair(binding.chassis, binding.lod), binding.path).second)
            throw std::runtime_error("Duplicate prepared normal-map selection");
    // Only schema 3 resources use strict I/O. Keep open() and sha256_file()
    // unchanged for explicit arguments, including their exact error messages.
    bool optional_pack_failure = false;
    std::shared_ptr<const platform::prepared::PackFileSet> active_files;
    std::map<std::string, platform::prepared::PackPayload> snapshots;
    const auto snapshot = [&](const std::string &path) -> platform::prepared::PackPayload & {
        auto found = snapshots.find(path);
        if (found == snapshots.end())
            found = snapshots.emplace(path, platform::prepared::read_pack_payload(*active_files, path)).first;
        return found->second;
    };
    const auto open_payload = [&](const std::string &path, bool from_pack)
        -> std::shared_ptr<std::istream> {
        optional_pack_failure = from_pack;
        if (from_pack) {
            auto input = snapshot(path).input;
            input->clear();
            input->seekg(0);
            return input;
        }
        return std::make_shared<std::ifstream>(open(path));
    };
    const auto hash_payload = [&](const std::string &path, bool from_pack) {
        optional_pack_failure = from_pack;
        if (from_pack)
            return snapshot(path).sha256;
        return platform::integrity::sha256_file(std::filesystem::u8path(path));
    };
    // Decoded files by pack and path. The near and distant models of a mech
    // usually name the same texture and normal map files, which are most of what
    // the prepared models keep in memory, so each file is decoded once (#1277).
    using FileKey = std::pair<const platform::prepared::PackFileSet *, std::string>;
    std::map<FileKey, std::shared_ptr<const platform::prepared::Textures>> loaded_textures;
    // A normal file is checked against the texture set it is read with.
    std::map<std::pair<FileKey, const platform::prepared::Textures *>,
             std::shared_ptr<const platform::prepared::Normals>>
        loaded_normals;
    const auto load_binding = [&](const auto &binding,
                                  const platform::prepared::PackModelSource *source) {
        optional_pack_failure = source != nullptr;
        active_files = source ? source->files : nullptr;
        const auto *model_characters = source ? "abcdefghijklmnopqrstuvwxyz0123456789_-"
                                               : "abcdefghijklmnopqrstuvwxyz0123456789_";
        if (binding.chassis.empty() || binding.chassis.size() > 32 ||
            binding.chassis.find_first_not_of(model_characters) !=
                std::string::npos ||
            (binding.lod != "0" && binding.lod != "1"))
            throw std::runtime_error("--cc-model requires a lowercase chassis ID and LOD 0 or 1");
        Model model;
        if (source) model.pack = source->pack;
        model.distance_lod = (binding.lod == "1");
        model.source_asset = "mech_" + binding.chassis + (binding.lod == "1" ? "_1.flt" : ".flt");
        optional_pack_failure = false;
        for (const auto &skin : options.skins) {
            if (skin.chassis != binding.chassis || skin.lod != binding.lod)
                continue;
            if (skin.index < 1 || skin.index > 135 || skin.path.empty() ||
                !model.skins.emplace(skin.index, PreparedSkinCache::normalize_key(skin.path)).second)
                throw std::runtime_error("Invalid or duplicate prepared skin selection");
        }
        optional_pack_failure = source != nullptr;
        platform::prepared::for_each_model_skin(
            *platform::prepared::configured_skin_catalog(), binding.chassis,
            [&](const auto &skin, int32_t prepared_index) {
                const auto lod = model.distance_lod ? 1 : 0;
                const auto &path = skin.textures[lod];
                const auto &files = skin.pack_files[lod];
                const auto key = files ? path : PreparedSkinCache::normalize_key(path);
                if (!model.skins.emplace(prepared_index, key).second)
                    throw std::runtime_error("Prepared catalog skin overrides a selected skin index");
                if (files) {
                    model.skin_sources.emplace(prepared_index, files);
                    model.skin_normals.emplace(prepared_index, skin.normals[lod]);
                }
            });
        if (!selected.insert(model.source_asset).second)
            throw std::runtime_error("Duplicate prepared model selection");
        const auto mat = surface_materials.find({binding.chassis, binding.lod});
        const auto normal = normals.find({binding.chassis, binding.lod});
        model.files =
            prepared_files({binding.mesh, binding.textures,
                            normal == normals.end() ? std::string{} : normal->second,
                            mat == surface_materials.end() ? std::string{} : mat->second,
                            source && source->emission ? *source->emission : std::string{}},
                           source);
        const auto kept =
            std::find_if(unselected_.begin(), unselected_.end(), [&](const Model &candidate) {
                return candidate.source_asset == model.source_asset &&
                       candidate.files == model.files;
            });
        if (kept != unselected_.end()) {
            // The skins come from this selection's catalog; everything read from files stays.
            model.mesh_sha256 = std::move(kept->mesh_sha256);
            model.mesh = std::move(kept->mesh);
            model.textures = std::move(kept->textures);
            model.normals = std::move(kept->normals);
            model.emissions = std::move(kept->emissions);
            model.surface_materials = std::move(kept->surface_materials);
            model.height_bindings = std::move(kept->height_bindings);
            unselected_.erase(kept);
            if (normal != normals.end())
                normals.erase(normal);
            if (mat != surface_materials.end())
                surface_materials.erase(mat);
            models_.push_back(std::move(model));
            return;
        }
        const bool declared_thor_socket = options.thor_socket.has_value() && binding.chassis == "thor";
        std::shared_ptr<std::istream> geometry;
        if (declared_thor_socket && source == nullptr) {
            auto [digest, stream] = read_bounded_mesh_payload(binding.mesh);
            model.mesh_sha256 = std::move(digest);
            geometry = std::move(stream);
        } else {
            if (declared_thor_socket || options.mech_headlights || mat != surface_materials.end())
                model.mesh_sha256 = hash_payload(binding.mesh, source != nullptr);
            geometry = open_payload(binding.mesh, source != nullptr);
        }
        const auto &source_sha = model.mesh_sha256;
        auto &shared_textures = loaded_textures[{active_files.get(), binding.textures}];
        std::shared_ptr<std::istream> textures;
        if (!shared_textures)
            textures = open_payload(binding.textures, source != nullptr);
        model.mesh = platform::prepared::read_mesh(*geometry);
        if (model.mesh.guard_fit && binding.chassis != "orion")
            throw std::runtime_error("Orion guard fit requires the stock Orion chassis");
        if (!shared_textures)
            shared_textures = std::make_shared<const platform::prepared::Textures>(
                platform::prepared::read_textures(*textures));
        model.textures = shared_textures;
        platform::prepared::validate_bindings(model.mesh, *model.textures);
        if (source && source->emission) {
            if (source->files->files.at(*source->emission) > mw34::emission::maximum_bytes)
                throw std::runtime_error("Prepared model emission exceeds its byte limit");
            auto emission = open_payload(*source->emission, true);
            for (auto &record : platform::prepared::read_model_emission(*emission, model.mesh,
                                                                        *model.textures))
                model.emissions.emplace(record.batch, std::move(record));
        }
        if (normal != normals.end()) {
            const bool from_pack = source && source->normals && *source->normals == normal->second;
            const FileKey file{from_pack ? active_files.get() : nullptr, normal->second};
            optional_pack_failure = from_pack;
            auto &shared_normals = loaded_normals[{file, model.textures.get()}];
            if (!shared_normals) {
                auto input = open_payload(normal->second, from_pack);
                shared_normals = std::make_shared<const platform::prepared::Normals>(
                    platform::prepared::read_normals(*input, *model.textures));
            }
            model.normals = shared_normals;
            normals.erase(normal);
            MW3_LOG(I, "Prepared normals loaded: %s, %zu images\n",
                         model.source_asset.c_str(), model.normals->images.size());
        }
        if (mat != surface_materials.end()) {
            const bool from_pack = source && source->materials && *source->materials == mat->second;
            optional_pack_failure = from_pack;
            const auto sidecar_bytes = from_pack ? snapshot(mat->second).bytes
                                                : std::filesystem::file_size(std::filesystem::u8path(mat->second));
            if (sidecar_bytes < 32 || sidecar_bytes > mw34::materials::max_surface_sidecar_bytes)
                throw std::runtime_error("Prepared height sidecar byte budget exceeded");
            const auto sidecar_sha = hash_payload(mat->second, from_pack);
            auto input = open_payload(mat->second, from_pack);
            const std::string expected_asset_id =
                binding.chassis + (binding.lod == "1" ? ":distance" : ":close");
            auto loaded = load_surface_materials(model.mesh, *model.textures, *model.normals, *input,
                                                 sidecar_bytes, expected_asset_id, source_sha,
                                                 sidecar_sha, surface_budget_);
            model.surface_materials = std::move(loaded.pack);
            model.height_bindings = std::move(loaded.height_bindings);
            if (hash_payload(binding.mesh, source != nullptr) !=
                    source_sha ||
                hash_payload(mat->second, from_pack) != sidecar_sha)
                throw std::runtime_error("Prepared height source changed during admission");
            surface_materials.erase(mat);
            MW3_LOG(I, "Prepared surface materials loaded: %s, %zu records\n",
                         model.source_asset.c_str(), model.surface_materials->records.size());
        }
        optional_pack_failure = source != nullptr;
        // Mesh colors are diagnostics from preparation. As in Core Critical's
        // existing adapter, a bound albedo supplies the final material color.
        for (auto &batch : model.mesh.batches)
            batch.color = 0xffffffff;
        platform::prepared::validate_mech_rig(model.mesh);
        MW3_LOG(I, "Prepared model loaded: %s, BWMESH%u, %zu batches, %zu materials\n",
                     model.source_asset.c_str(), model.mesh.version, model.mesh.batches.size(),
                     model.textures->images.size());
        models_.push_back(std::move(model));
    };
    bool has_pack_models = false;
    for (const auto &binding : options.models) {
        const auto &source = binding.pack_source;
        if (!source) {
            load_binding(binding, nullptr);
            continue;
        }
        has_pack_models = true;
        try {
            load_binding(binding, source.get());
        } catch (const std::exception &error) {
            // Explicit auxiliary selections remain fatal even on a pack model.
            if (!optional_pack_failure)
                throw;
            // Leave explicit selections for the existing unmatched-selection checks.
            if (source->normals) normals.erase({binding.chassis, binding.lod});
            if (source->materials) surface_materials.erase({binding.chassis, binding.lod});
            const auto *problem = dynamic_cast<const platform::prepared::PackVisualError *>(&error);
            std::string prefix;
            if (problem)
                prefix = problem->code + ": ";
            else if (dynamic_cast<const std::filesystem::filesystem_error *>(&error))
                prefix = "file-missing: ";
            sdlfe::log::line(sdlfe::log::Level::warn,
                            "%sPack visuals %s: %s LOD %s skipped: %s; using base model\n",
                            prefix.c_str(), source->pack.c_str(), binding.chassis.c_str(),
                            binding.lod.c_str(), error.what());
        }
    }
    if (!surface_materials.empty())
        throw std::runtime_error("A prepared surface-material selection has no matching model/LOD");
    if (!normals.empty())
        throw std::runtime_error("A prepared normal-map selection has no matching model/LOD");
    cockpits_.select(options.cockpits, surface_budget_);
    // Cockpits come only from packs (there is no --cc-cockpit), so a pack with
    // only a cockpit counts as pack visuals for the lighting checks.
    const bool has_pack_visuals = has_pack_models || !options.cockpits.empty();
    if (options.lighting != "off" && models_.empty() && !has_pack_visuals)
        throw std::runtime_error("Prepared lighting requires at least one --cc-model selection");
    const bool has_explicit_models = std::any_of(options.models.begin(), options.models.end(),
        [](const auto &binding) { return !binding.pack_source; });
    const bool has_explicit_normals = std::any_of(options.normals.begin(), options.normals.end(),
        [&](const auto &normal) {
            return std::none_of(options.models.begin(), options.models.end(), [&](const auto &binding) {
                return binding.pack_source && binding.chassis == normal.chassis && binding.lod == normal.lod &&
                       binding.pack_source->normals && *binding.pack_source->normals == normal.path;
            });
        });
    if (options.lighting == "normal") {
        if ((has_explicit_models && !has_explicit_normals) ||
            (!has_pack_visuals && options.normals.empty()))
            throw std::runtime_error("Normal lighting requires --cc-model-normals");
        if (!has_explicit_models && options.normals.empty())
            MW3_LOG(I, "Pack visuals: no model normal maps; default uses model vertex normals\n");
    }
    thor_socket_.reset(); // checked again below, against the models now selected
    if (options.thor_socket) {
        const auto reject = [](const char *reason) {
            MW3_LOG(W, "Prepared Thor socket rejected: %s\n", reason);
        };
        if (!thor_socket::is_valid(*options.thor_socket)) {
            reject("invalid socket configuration");
        } else {
            const Model *close_thor = nullptr;
            const Model *far_thor = nullptr;
            for (const auto &model : models_) {
                if (model.disabled)
                    continue;
                if (model.source_asset == "mech_thor.flt")
                    close_thor = &model;
                else if (model.source_asset == "mech_thor_1.flt")
                    far_thor = &model;
            }
            if (!close_thor || !far_thor) {
                reject("requires both Thor LOD 0 and LOD 1");
            } else if (close_thor->mesh.version != 6 || far_thor->mesh.version != 6) {
                reject("requires BWMESH6 for both Thor LODs");
            } else if (close_thor->mesh_sha256 != options.thor_socket->sha256_lod0 ||
                       far_thor->mesh_sha256 != options.thor_socket->sha256_lod1) {
                reject("mesh SHA-256 mismatch");
            } else if (!validate_thor_lod_layout(close_thor->mesh, false) ||
                       !validate_thor_lod_layout(far_thor->mesh, true)) {
                reject("unexpected Thor lhand batch layout");
            } else {
                thor_socket_ = *options.thor_socket;
            }
        }
    }
}

bool PreparedModels::holds_all(const sdlfe::CoreCriticalAssets &options) const {
    return models_.size() == options.models.size() && cockpits_.size() == options.cockpits.size();
}

const platform::prepared::Image *PreparedModels::named_texture(const char *name) const {
    if (name)
        for (const auto &image : named_.images)
            if (image.name == name)
                return &image;
    return nullptr;
}

std::shared_ptr<const platform::prepared::Textures>
PreparedModels::resolve_skin(const std::string &source_asset, int32_t index) const {
    const auto visual = resolve_skin_visual(source_asset, index);
    if (!visual)
        return {};
    return {visual, &visual->textures};
}

std::shared_ptr<const PreparedSkinVisual>
PreparedModels::resolve_skin_visual(const std::string &source_asset, int32_t index) const {
    const auto *model = model_for_asset(source_asset);
    if (!model || index == 0)
        return {};
    const auto found = model->skins.find(index);
    std::string problem_code, problem_detail;
    if (found != model->skins.end() && !model->failed_skins.count(index)) {
        try {
            const auto prior_evictions = skin_cache_.evictions();
            const auto source = model->skin_sources.find(index);
            const auto *files = source == model->skin_sources.end() ? nullptr : source->second.get();
            const auto normal = model->skin_normals.find(index);
            const std::string no_normals;
            const auto &normal_path =
                normal == model->skin_normals.end() ? no_normals : normal->second;
            auto visual = skin_cache_.resolve_visual_normalized(
                found->second, model->mesh, files, normal_path);
            if (skin_cache_.evictions() > prior_evictions && !warned_skin_eviction_) {
                MW3_LOG(I,
                             "Prepared skin cache eviction: %zu bytes decoded, budget %zu, %zu evictions\n",
                             skin_cache_.bytes(), skin_cache_.budget(),
                             skin_cache_.evictions());
                warned_skin_eviction_ = true;
            }
            if (model->logged_skins.insert(index).second)
                MW3_LOG(I, "Prepared skin selected: %s index %d\n", model->source_asset.c_str(), index);
            return visual;
        } catch (const std::exception &error) {
            const auto *problem = dynamic_cast<const platform::prepared::PackVisualError *>(&error);
            if (problem)
                problem_code = problem->code;
            if (model->skin_sources.count(index))
                problem_detail = std::string(" (") + error.what() + ")";
            model->failed_skins.insert(index);
        }
    }
    if (!model->warned_skin_fallback || !problem_detail.empty()) {
        if (!problem_code.empty() || !problem_detail.empty()) {
            const auto prefix = problem_code.empty() ? std::string{} : problem_code + ": ";
            sdlfe::log::line(sdlfe::log::Level::warn,
                            "%sPrepared skin fallback: %s index %d missing or invalid; "
                            "using primary%s\n",
                            prefix.c_str(), model->source_asset.c_str(), index,
                            problem_detail.c_str());
        } else {
            MW3_LOG(W, "Prepared skin fallback: %s index %d missing or invalid; using primary%s\n",
                         model->source_asset.c_str(), index, problem_detail.c_str());
        }
        model->warned_skin_fallback = true;
    }
    return {};
}

const PreparedModels::Model *
PreparedModels::model_for_asset(const std::string &source_asset) const {
    for (const auto &model : models_)
        if (model.source_asset == source_asset)
            return model.disabled ? nullptr : &model;

    const auto requested = mech_asset_key(source_asset);
    if (!requested)
        return nullptr;

    const Model *closest = nullptr;
    for (const auto &model : models_) {
        if (model.disabled) continue;
        const auto candidate = mech_asset_key(model.source_asset);
        if (!candidate || candidate->chassis != requested->chassis)
            continue;
        if (!closest || candidate->distance_lod == requested->distance_lod)
            closest = &model;
    }
    return closest;
}

PreparedTextureResources
PreparedModels::resources_for_assets(const std::vector<std::string> &source_assets) const {
    PreparedTextureResources resources;
    std::set<std::string> seen_source_assets;
    std::set<const Model *> seen_models;
    std::set<const platform::prepared::Image *> seen_textures;
    std::set<const platform::prepared::NormalImage *> seen_normals;

    for (const auto &source_asset : source_assets) {
        if (source_asset.empty() || !seen_source_assets.insert(source_asset).second)
            continue;
        // Share exact draw selection semantics so mission warmup prepares only
        // models that subsequent in-mission draws can actually select.
        const Model *selected = model_for_asset(source_asset);
        if (!selected)
            continue;
        ++resources.matched_source_assets;
        if (!seen_models.insert(selected).second)
            continue;

        // Warmup currently selects only rigid models. Mixed-bone models
        // upload immutable geometry on first draw and use per-draw palettes.
        const bool mixed_bone_model = selected->mesh.version == 4 &&
            std::any_of(selected->mesh.batches.begin(), selected->mesh.batches.end(),
                        [](const auto &batch) { return !batch.donor_indices.empty(); });
        if (!mixed_bone_model)
            for (const auto &batch : selected->mesh.batches)
                resources.rigid_batches.push_back(&batch);

        for (std::size_t batch_index = 0; batch_index < selected->mesh.batches.size();
             ++batch_index) {
            const auto texture_index = selected->textures->bindings.at(batch_index);
            const auto *texture = &selected->textures->images.at(texture_index);
            if (seen_textures.insert(texture).second)
                resources.textures.push_back(texture);

            if (!selected->normals->bindings.empty()) {
                const auto normal_index = selected->normals->bindings.at(batch_index);
                if (normal_index != platform::prepared::no_normal) {
                    const auto *normal = &selected->normals->images.at(normal_index);
                    if (seen_normals.insert(normal).second)
                        resources.normals.push_back(normal);
                }
            }
        }
    }
    return resources;
}

void PreparedModels::disable_pack_model(const Model &model, const std::exception &error) const {
    if (model.disabled) return;
    model.disabled = true;
    // This model is disabled once; unrelated models must each report their own
    // mismatch rather than consume one shared call site's repeat allowance.
    sdlfe::log::line(sdlfe::log::Level::warn,
                    "visual-skeleton-mismatch: warning: Pack visuals %s: %s disabled for session: %s; using base model\n",
                    model.pack.c_str(), model.source_asset.c_str(), error.what());
}

const std::vector<::platform::prepared::Vertex> &PreparedBatchDraw::cpu_vertices() const {
    if (!deformed.empty() || donor_world.empty())
        return deformed.empty() ? batch->vertices : deformed;
    deformed = batch->vertices;
    for (size_t vertex = 0; vertex < deformed.size(); ++vertex) {
        auto &value = deformed[vertex];
        const auto &bone = donor_world.at(batch->donor_indices.at(vertex));
        const auto position = math::point(bone, {value[0], value[1], value[2]});
        const auto inverse = math::inverse(bone);
        const auto normal = math::unit(
            {inverse[0] * value[3] + inverse[4] * value[4] + inverse[8] * value[5],
             inverse[1] * value[3] + inverse[5] * value[4] + inverse[9] * value[5],
             inverse[2] * value[3] + inverse[6] * value[4] + inverse[10] * value[5]});
        for (unsigned axis = 0; axis < 3; ++axis) {
            value[axis] = float(position[axis]);
            value[axis + 3] = float(normal[axis]);
        }
    }
    return deformed;
}

PreparedModelDraw PreparedModels::draw(const platform::ModelDrawContext &context,
                                      bool gpu_skinning, bool lab_preview) const {
    const auto *node = static_cast<const Node *>(context.node);
    const auto *model = node && node->source_asset ? model_for_asset(node->source_asset->name) : nullptr;
    try { return draw_impl(context, gpu_skinning, lab_preview); }
    catch (const std::exception &error) {
        if (!model || model->pack.empty()) throw;
        disable_pack_model(*model, error);
        return {};
    }
}

std::optional<Matrix> PreparedModels::donor_headlight_socket(
    const platform::ModelDrawContext &context, const std::string &bone_name,
    std::vector<std::uintptr_t> *ancestry) const {
    const auto *node = static_cast<const Node *>(context.node);
    const auto *model = node && node->source_asset ? model_for_asset(node->source_asset->name) : nullptr;
    try { return donor_headlight_socket_impl(context, bone_name, ancestry); }
    catch (const std::exception &error) {
        if (!model || model->pack.empty()) throw;
        disable_pack_model(*model, error);
        if (ancestry) ancestry->clear();
        return std::nullopt;
    }
}

// Whether the live mech has every frame the model needs. The answer only changes with the
// mech's parts, so it is kept with them.
live_hierarchy::Cache::Entry::ModelCheck &
PreparedModels::model_check(live_hierarchy::Cache::Entry &hierarchy, const Model &selected) {
    for (auto &check : hierarchy.checks)
        if (check.model == &selected)
            return check;
    const auto &poses = hierarchy.live.poses;
    const auto &references = selected.mesh.rig.references;
    const auto &batches = selected.mesh.batches;
    auto &check = hierarchy.checks.emplace_back();
    check.model = &selected;
    check.missing_rig_frame =
        std::any_of(references.begin(), references.end(),
                    [&](const auto &reference) { return !poses.count(reference.name); });
    check.missing_batch_frame =
        std::any_of(batches.begin(), batches.end(),
                    [&](const auto &batch) { return !batch_frames_present(batch, poses); });
    return check;
}

// Throws when the model names a part its source mech does not have exactly once.
void PreparedModels::require_model_sources(const Node &root, const Model &selected) {
    const auto &references = selected.mesh.rig.references;
    for (size_t b = 0; b < selected.mesh.batches.size(); ++b) {
        const auto &batch = selected.mesh.batches[b];
        require_batch_source(root, batch.owner, b, "owner");
        require_batch_source(root, batch.visibility, b, "visibility");
        require_batch_source(root, batch.placement_frame, b, "placement_frame");
        require_batch_source(root, batch.joint_frame, b, "joint_frame");
        require_batch_source(root, batch.anchor_control, b, "anchor_control");
    }
    for (size_t r = 0; r < references.size(); ++r) {
        const auto &name = references[r].name;
        const auto &nodes = root.source_asset->nodes;
        const auto found = nodes.find(name);
        if (found != nodes.end()) {
            if (found->second != 1)
                throw binding_error(root, name, r, nullptr,
                                    "count " + std::to_string(found->second));
            continue; // Canonical-present detached controls retain the existing solver behavior.
        }
        const bool toe = name == "ltoe01" || name == "ltoe02" || name == "ltoe03" ||
                         name == "rtoe01" || name == "rtoe02" || name == "rtoe03";
        if (selected.mesh.version != 4 || !selected.distance_lod || !toe)
            throw binding_error(root, name, r, nullptr, "absent");

        // Original distance trees omit these donor-only toes. Mandatory fields above
        // already reject any batch using an absent toe; only visual solver references
        // can reach this exception. Do not infer LOD from the source name spelling.
        const char *foot = name.front() == 'l' ? "lfoot" : "rfoot";
        for (const char *anchor : {foot, "torso"}) {
            const auto canonical = nodes.find(anchor);
            if (canonical == nodes.end())
                throw binding_error(root, name, r, nullptr,
                                    std::string("dependency ") + anchor + " absent");
            if (canonical->second != 1)
                throw binding_error(root, name, r, nullptr,
                                    std::string("dependency ") + anchor + " count " +
                                        std::to_string(canonical->second));
            bool rest_found = false;
            for (const auto &reference : references)
                rest_found |= reference.name == anchor;
            if (!rest_found)
                throw binding_error(root, name, r, nullptr,
                                    std::string("dependency ") + anchor + " rest absent");
        }
    }
}

PreparedModelDraw PreparedModels::draw_impl(const platform::ModelDrawContext &context,
                                       bool gpu_skinning, bool lab_preview) const {
    sdlfe::CpuInterval interval(cpu_profile_ ? &cpu_statistics_.selection_ticks : nullptr);
    frame_trace::ScopedModelAggregateSample trace_selection(
        frame_trace::prepared_model_aggregators().selection);
    if (cpu_profile_)
        ++cpu_statistics_.calls;
    PreparedModelDraw output;
    const auto *node = static_cast<const Node *>(context.node);
    if (!node || !node->source_asset || !context.ordinary || context.morphing || context.overlay ||
        !std::isfinite(context.opacity) || context.opacity < 0.f || context.opacity > 1.f)
        return output;
    if (!node->model || node->model->count(0x14) != node->source_model_vertices)
        return output;
    const Model *selected = model_for_asset(node->source_asset->name);
    if (!selected)
        return output;
    const auto *root = source_root(node, true);
    if (!root)
        return output; // ambiguous ancestry keeps the ordinary native geometry
    auto &hierarchy = hierarchies_->resolve(root);
    const auto &live = hierarchy.live;
    const auto requested_asset = mech_asset_key(node->source_asset->name);
    const auto selected_asset = mech_asset_key(selected->source_asset);
    const bool cross_lod_fallback =
        requested_asset && selected_asset && requested_asset->chassis == selected_asset->chassis &&
        requested_asset->distance_lod != selected_asset->distance_lod;
    auto &check = model_check(hierarchy, *selected);
    const bool missing_live_rig_frame = check.missing_rig_frame;
    const bool missing_live_batch_frame = check.missing_batch_frame;

    // A detached subtree and a cross-LOD selection can legitimately lack frames
    // required by the selected geometry. Decide those cases before strict source
    // binding checks, which remain authoritative for exact attached models.
    if (cross_lod_fallback && (missing_live_rig_frame || missing_live_batch_frame)) {
        // Native distance geometry can be untextured. Report the declined
        // replacement once per selected model instead of silently drawing it flat.
        if (!selected->warned_cross_lod_fallback) {
            MW3_LOG(W,
                         "Prepared model fallback: %s cannot use %s (missing live frames); "
                         "retaining native geometry, which may be untextured. "
                         "Load a matching prepared LOD.\n",
                         node->source_asset->name.c_str(), selected->source_asset.c_str());
            selected->warned_cross_lod_fallback = true;
        }
        return output;
    }
    if (!root->source_asset_root && (missing_live_rig_frame || missing_live_batch_frame))
        return output;

    if (!check.sources_valid) {
        require_model_sources(*root, *selected);
        check.sources_valid = true;
    }
    // The pack's model is placed by undoing this part's own transform. A part
    // scaled flat has no way back, so the game's own model draws it (#1203).
    const auto &part = live.nodes.at(node);
    if (mw34::sun::is_flattened(part))
        return output;
    if (selected->mesh.version == 4 && has_flattened_part(live))
        return output;
    const auto inverse_node = math::inverse(part);
    const auto root_camera = math::product(from_native(context.model_to_camera), inverse_node);
    const auto root_world = math::product(from_native(context.model_to_world), inverse_node);
    math::Pose donor;
    if (selected->mesh.version == 4) {
        sdlfe::CpuInterval retarget(cpu_profile_ ? &cpu_statistics_.retarget_ticks : nullptr);
        frame_trace::ScopedModelAggregateSample trace_retarget(
            frame_trace::prepared_model_aggregators().retarget);
        donor.world = selected->pose.resolve(live.poses, [&] {
            return donor_pose(platform::prepared::rig_for(selected->mesh.rig), live.poses).world;
        });
    }
    std::array<float, 2> guard_weights{};
    const auto &guard_fit = selected->mesh.guard_fit;
    if (guard_fit && !lab_preview && source_node_name(node, root) == "hip_polys") {
        guard_weights = orion_guard_weights(live, *guard_fit);
        if (!selected->logged_guard_clearance && (guard_weights[0] > 0.0f || guard_weights[1] > 0.0f)) {
            selected->logged_guard_clearance = true;
            MW3_LOG(I, "Orion guard clearance applied: %s, weights %.3f %.3f\n",
                         selected->source_asset.c_str(), guard_weights[0], guard_weights[1]);
        }
    }
    output.replace = true;
    const auto skin = resolve_skin_visual(selected->source_asset, node->prepared_skin_index);
    const std::shared_ptr<const platform::prepared::Textures> skin_owner =
        skin ? std::shared_ptr<const platform::prepared::Textures>(skin, &skin->textures) : nullptr;
    const auto &textures = skin ? skin->textures : *selected->textures;
    const auto &normals =
        skin && !skin->normals.bindings.empty() ? skin->normals : *selected->normals;
    const std::set<size_t> *skin_emissions = nullptr;
    if (skin && !selected->emissions.empty()) {
        auto &entry = selected->skin_emissions[node->prepared_skin_index];
        if (entry.skin.lock() != skin) {
            // Compare actual color data once for each decoded skin. Texture
            // header hashes are cache tags, and a skin can reorder its images.
            std::set<size_t> matches;
            for (const auto &emission : selected->emissions) {
                const auto index = emission.first;
                const auto &base = selected->textures->images.at(selected->textures->bindings.at(index));
                const auto &paint = textures.images.at(textures.bindings.at(index));
                if (base.name == paint.name && base.width == paint.width &&
                    base.height == paint.height && base.pixels == paint.pixels)
                    matches.insert(index);
            }
            entry = {skin, std::move(matches)};
        }
        skin_emissions = &entry.batches;
    }
    for (size_t index = 0; index < selected->mesh.batches.size(); ++index) {
        const auto &batch = selected->mesh.batches[index];
        const auto &visibility = batch.visibility.empty() ? batch.owner : batch.visibility;
        if (visibility != source_node_name(node, root) ||
            !live.poses.count(batch.owner))
            continue;
        PreparedBatchDraw draw;
        draw.batch = &batch;
        draw.source_mesh_sha256 = selected->mesh_sha256;
        if (context.temporal.valid) {
            draw.temporal_identity = {false, reinterpret_cast<std::uintptr_t>(root),
                                      root->fixture_life, std::uint32_t(index)};
        }
        draw.texture_owner = skin_owner;
        draw.texture = &textures.images.at(textures.bindings[index]);
        if (!skin_emissions || skin_emissions->count(index)) {
            const auto emission = selected->emissions.find(index);
            if (emission != selected->emissions.end())
                draw.emission = &emission->second;
        }
        if (!skin_owner && index < selected->height_bindings.size())
            draw.height_binding = selected->height_bindings[index];
        if (!normals.bindings.empty()) {
            const auto normal = normals.bindings[index];
            if (normal != platform::prepared::no_normal) {
                draw.normal = &normals.images.at(normal);
                if (skin && &normals == &skin->normals)
                    draw.normal_owner = skin_owner;
            }
        }
        if (!skin_owner && selected->surface_materials && !selected->surface_materials->bindings.empty()) {
            const auto sm_index = selected->surface_materials->bindings[index];
            if (sm_index != ::mw34::materials::no_surface_material &&
                sm_index < selected->surface_materials->records.size())
                draw.surface_material = selected->surface_materials->records[sm_index].get();
        }
        if (selected->mesh.version != 4) {
            draw.camera = placed(root_camera, live.poses, batch);
            draw.world = placed(root_world, live.poses, batch);
            if (guard_fit && batch.guard_side) {
                const auto side = batch.guard_side - 1;
                const auto weight = guard_weights[side];
                if (weight > 0.0f) {
                    shift_orion_guard(draw.camera, guard_fit->shifts[side], weight);
                    shift_orion_guard(draw.world, guard_fit->shifts[side], weight);
                }
            }
        } else {
            const auto camera = math::product(root_camera, math::inverse(math::axis()));
            const auto world = math::product(root_world, math::inverse(math::axis()));
            if (batch.donor_indices.empty()) {
                draw.camera = math::product(camera, donor.world.at(batch.donor_bone));
                draw.world = math::product(world, donor.world.at(batch.donor_bone));
            } else {
                sdlfe::CpuInterval deform(cpu_profile_ ? &cpu_statistics_.deform_ticks : nullptr);
                draw.camera = camera;
                draw.world = world;
                draw.donor_bones.reserve(donor.world.size());
                for (const auto &bone : donor.world) {
                    mw34::skinning::Bone rows;
                    const auto inverse = math::inverse(bone);
                    for (unsigned row = 0; row < 3; ++row)
                        for (unsigned column = 0; column < 4; ++column) {
                            rows.world[row * 4 + column] = float(bone[row * 4 + column]);
                            rows.normal[row * 4 + column] = column < 3
                                ? float(inverse[column * 4 + row]) : 0.f;
                        }
                    for (const auto &matrix : {rows.world, rows.normal})
                        for (float value : matrix)
                            if (!std::isfinite(value))
                                throw std::runtime_error("Prepared bone exceeds float range");
                    draw.donor_bones.push_back(rows);
                }
                draw.donor_world = donor.world;
                if (!gpu_skinning)
                    (void)draw.cpu_vertices();
            }
        }
        output.batches.push_back(std::move(draw));
    }
    return output;
}

bool PreparedModels::has_binding(const platform::ModelDrawContext &context) const {
    const auto *node = static_cast<const Node *>(context.node);
    if (!node || !node->source_asset)
        return false;
    return model_for_asset(node->source_asset->name) != nullptr;
}

std::optional<Matrix>
PreparedModels::donor_headlight_socket_impl(const platform::ModelDrawContext &context,
                                       const std::string &bone_name,
                                       std::vector<std::uintptr_t> *ancestry) const {
    if (ancestry)
        ancestry->clear();
    const auto *node = static_cast<const Node *>(context.node);
    if (!node || !node->source_asset || !context.model_to_world || !context.ordinary ||
        context.morphing || context.overlay || context.opacity != 1 || bone_name.empty())
        return std::nullopt;
    const auto *root = source_root(node);
    if (!root)
        return std::nullopt;
    const Model *selected = model_for_asset(node->source_asset->name);
    if (!selected || selected->mesh.version != 4 || selected->mesh.rig.bones.empty())
        return std::nullopt;
    int bone_index = -1;
    for (std::size_t i = 0; i < selected->mesh.rig.bones.size(); ++i) {
        const auto &b = selected->mesh.rig.bones[i];
        if (b.name == bone_name || b.control == bone_name) {
            bone_index = static_cast<int>(i);
            break;
        }
    }
    if (bone_index < 0)
        return std::nullopt;
    const auto live = live_hierarchy::build(root);
    const auto it_node = live.nodes.find(node);
    if (it_node == live.nodes.end())
        return std::nullopt;
    if (mw34::sun::is_flattened(it_node->second) || has_flattened_part(live))
        return std::nullopt; // As in original_headlight_socket.
    if (ancestry) {
        const auto &ctrl = selected->mesh.rig.bones[static_cast<std::size_t>(bone_index)].control;
        const auto it = live.targets.find(!ctrl.empty() ? ctrl : bone_name);
        if (it != live.targets.end()) {
            const Node *curr = it->second;
            std::set<const Node *> seen;
            while (curr && seen.insert(curr).second) {
                ancestry->push_back(reinterpret_cast<std::uintptr_t>(curr));
                if (curr == root || curr->parent_count() != 1 ||
                    curr->parents[0]->source_asset != root->source_asset)
                    break;
                curr = curr->parents[0];
            }
        }
    }
    const auto rig = platform::prepared::rig_for(selected->mesh.rig);
    const auto donor = donor_pose(rig, live.poses);
    if (static_cast<std::size_t>(bone_index) >= donor.world.size())
        return std::nullopt;
    const auto root_world =
        math::product(from_native(context.model_to_world), math::inverse(it_node->second));
    const auto world = math::product(root_world, math::inverse(math::axis()));
    return math::product(world, donor.world.at(static_cast<std::size_t>(bone_index)));
}

std::string_view PreparedModels::headlight_mesh_identity(const std::string &source_asset) const {
    const auto *selected = model_for_asset(source_asset);
    if (selected && selected->source_asset == source_asset) {
        return selected->mesh_sha256;
    }
    return {};
}

std::optional<Matrix>
PreparedModels::batch_socket_lookup(const platform::ModelDrawContext &context,
                                    std::size_t batch_index,
                                    BatchSocketFailurePolicy failure_policy,
                                    std::vector<std::uintptr_t> *ancestry) const {
    if (ancestry)
        ancestry->clear();
    const auto *node = static_cast<const Node *>(context.node);
    if (!node || !node->source_asset || !context.model_to_world || !context.ordinary ||
        context.morphing || context.overlay || context.opacity != 1) {
        return std::nullopt;
    }

    const auto *root = source_root(node);
    if (!root)
        return std::nullopt;
    const auto *selected = model_for_asset(node->source_asset->name);
    if (!selected || selected->source_asset != node->source_asset->name ||
        selected->mesh.version == 4 || batch_index >= selected->mesh.batches.size()) {
        return std::nullopt;
    }

    try {
        const auto live = live_hierarchy::build(root);
        const auto node_pose = live.nodes.find(node);
        if (node_pose == live.nodes.end())
            return std::nullopt;
        if (mw34::sun::is_flattened(node_pose->second))
            return std::nullopt; // As in original_headlight_socket.
        const auto &batch = selected->mesh.batches[batch_index];
        if (!batch_frames_present(batch, live.poses))
            return std::nullopt;

        const auto receiver =
            live.targets.find(batch.visibility.empty() ? batch.owner : batch.visibility);
        if (receiver == live.targets.end())
            return std::nullopt;
        const Node *current = receiver->second;
        std::vector<std::uintptr_t> chain;
        while (current && chain.size() < 64) {
            chain.push_back(reinterpret_cast<std::uintptr_t>(current));
            if (current == root)
                break;
            if (current->parent_count() != 1 || !current->parents || !current->parents[0] ||
                current->parents[0]->source_asset != root->source_asset) {
                return std::nullopt;
            }
            current = current->parents[0];
        }
        if (!current || current != root)
            return std::nullopt;

        const auto root_world =
            math::product(from_native(context.model_to_world), math::inverse(node_pose->second));
        auto world = placed(root_world, live.poses, batch);
        if (selected->mesh.guard_fit && batch.guard_side) {
            const auto side = batch.guard_side - 1;
            const auto &fit = *selected->mesh.guard_fit;
            const auto weights = orion_guard_weights(live, fit);
            shift_orion_guard(world, fit.shifts[side], weights[side]);
        }
        if (ancestry)
            *ancestry = std::move(chain);
        return world;
    } catch (const std::exception &error) {
        if (failure_policy == BatchSocketFailurePolicy::ReadOnly) {
            if (ancestry)
                ancestry->clear();
            return std::nullopt;
        }
        if (selected->pack.empty())
            throw;
        disable_pack_model(*selected, error);
        if (ancestry)
            ancestry->clear();
        return std::nullopt;
    } catch (...) {
        if (failure_policy == BatchSocketFailurePolicy::ReadOnly) {
            if (ancestry)
                ancestry->clear();
            return std::nullopt;
        }
        throw;
    }
}

std::optional<Matrix>
PreparedModels::batch_headlight_socket(const platform::ModelDrawContext &context,
                                       std::size_t batch_index,
                                       std::vector<std::uintptr_t> *ancestry) const {
    return batch_socket_lookup(context, batch_index, BatchSocketFailurePolicy::OrdinaryHeadlight,
                               ancestry);
}

std::optional<std::array<float, 3>>
PreparedModels::thor_muzzle(const platform::ModelDrawContext &context) const {
    if (!thor_socket_)
        return std::nullopt;
    ScopedFloatState float_state;
    const auto *node = static_cast<const Node *>(context.node);
    if (!node || !node->source_asset || !context.model_to_world || !context.ordinary ||
        context.morphing || context.overlay || context.opacity != 1.f)
        return std::nullopt;
    const bool is_close_thor = node->source_asset->name == "mech_thor.flt";
    const bool is_far_thor = node->source_asset->name == "mech_thor_1.flt";
    if (!is_close_thor && !is_far_thor)
        return std::nullopt;
    if (!node->model || node->source_model_vertices == 0 ||
        node->model->count(0x14) != node->source_model_vertices)
        return std::nullopt;
    for (int i = 0; i < 12; ++i)
        if (!std::isfinite(context.model_to_world[i]))
            return std::nullopt;

    const Model *selected = model_for_asset(node->source_asset->name);
    if (!selected || selected->disabled || selected->source_asset != node->source_asset->name ||
        selected->mesh.version != 6)
        return std::nullopt;
    const std::string &expected_sha =
        is_far_thor ? thor_socket_->sha256_lod1 : thor_socket_->sha256_lod0;
    if (selected->mesh_sha256 != expected_sha)
        return std::nullopt;

    const auto *root = source_root(node);
    if (!root || source_node_name(node, root) != "lhand" ||
        !has_active_ancestry_to_root(node, root))
        return std::nullopt;

    const auto &weapon_indices =
        is_far_thor ? thor_socket::kFarWeaponBatchIndices : thor_socket::kCloseWeaponBatchIndices;
    std::vector<std::uintptr_t> ancestry;
    const auto socket_world = batch_socket_lookup(
        context, weapon_indices[0], BatchSocketFailurePolicy::ReadOnly, &ancestry);
    if (!socket_world || ancestry.empty() ||
        ancestry.front() != reinterpret_cast<std::uintptr_t>(node) ||
        ancestry.back() != reinterpret_cast<std::uintptr_t>(root))
        return std::nullopt;
    for (const std::uintptr_t address : ancestry) {
        if (!node_is_active_and_healthy(reinterpret_cast<const Node *>(address)))
            return std::nullopt;
    }

    const auto &local = thor_socket_->local_offset;
    const auto world = math::point(*socket_world, {static_cast<double>(local[0]),
                                                   static_cast<double>(local[1]),
                                                   static_cast<double>(local[2])});
    const std::array<float, 3> result{static_cast<float>(world[0]), static_cast<float>(world[1]),
                                      static_cast<float>(world[2])};
    for (const float coordinate : result)
        if (!std::isfinite(coordinate))
            return std::nullopt;
    return result;
}

} // namespace cc_mw3_re
