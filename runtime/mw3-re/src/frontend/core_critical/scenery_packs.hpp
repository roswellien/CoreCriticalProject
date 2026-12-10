#pragma once

#include "scenery_placeholder.hpp"

#include <nlohmann-json/json.hpp>

#include "frontend/sdl/log.h"
#include "platform/sha256.hpp"
#include "upgrades/mods/content_io.h"

#include <sstream>

namespace cc_mw3_re {

class SceneryPacks {
  using Json = nlohmann::json;
  using Node = zcls::Node;
  using Path = std::filesystem::path;
  using Mesh = ::platform::prepared::Mesh;
  using Textures = ::platform::prepared::Textures;

  static constexpr unsigned roles_per_tree = 11;
  static constexpr std::size_t max_packs = 8;
  static constexpr std::size_t max_payload = 4 * 1024 * 1024;
  static constexpr std::size_t max_total_payload = 64 * 1024 * 1024;

  struct Resource {
    Mesh mesh;
    std::shared_ptr<const Textures> textures;
  };

  struct Role {
    std::uint32_t node, slot, resource;
  };

  struct Placement {
    std::uint32_t root;
    std::array<Role, roles_per_tree> roles{};
    bool valid_roles = false;
  };

  struct Pack {
    std::string id;
    std::vector<Placement> placements;
    std::vector<std::shared_ptr<const Resource>> resources;
  };

  struct Admitted {
    const Pack* pack;
    const Placement* placement;
    unsigned part;
  };

public:
  struct Draw {
    PreparedBatchDraw batch;
    std::uint32_t root, slot;
    unsigned part;
  };

  void load(const std::vector<std::string>& roots) {
    std::size_t payload_budget = max_total_payload;
    for (std::size_t index = 0; index < std::min(roots.size(), max_packs); ++index) {
      const auto& root = roots[index];
      try {
        auto remaining_budget = payload_budget;
        packs_.push_back(read_pack(std::filesystem::u8path(root), remaining_budget));
        payload_budget = remaining_budget;
      } catch (const std::exception& problem) {
        MW3_LOG(W, "[SCENERY_PACK] skipped %s: %s\n", root.c_str(), problem.what());
      }
    }
  }

  void add_source_request(std::vector<zcls::ZbdSourceRequest>& requests) {
    if (packs_.empty())
      return;
    const auto existing = std::find_if(requests.begin(), requests.end(), [](const auto& source) {
      return source.member == scenery_placeholder::member;
    });
    if (existing != requests.end() &&
        (existing->sha256 != scenery_placeholder::sha256 ||
         existing->bytes != scenery_placeholder::bytes)) {
      MW3_LOG(W, "[SCENERY_PACK] conflicting archive proof; placements will stay stock\n");
      return;
    }
    auto* source = existing == requests.end()
        ? &requests.emplace_back(zcls::ZbdSourceRequest{std::string(scenery_placeholder::member),
             std::string(scenery_placeholder::sha256), scenery_placeholder::bytes, {}, {}})
        : &*existing;
    for (const auto& pack : packs_)
      for (const auto& placement : pack.placements) {
        if (!placement.valid_roles)
          continue;
        source->observed_nodes.insert(placement.root);
        for (const auto& role : placement.roles)
          source->observed_nodes.insert(role.node);
      }
  }

  void bind(bool loaded) {
    draws_.clear();
    observed_.clear();
    epoch_ = zcls::world_source_epoch();
    if (!loaded || packs_.empty())
      return;
    std::string member = zcls::zbd_path();
    std::replace(member.begin(), member.end(), '\\', '/');
    if (member != scenery_placeholder::member)
      return;
    std::map<std::uint32_t, unsigned> used_roots, used_nodes;
    for (const auto& pack : packs_)
      for (const auto& tree : pack.placements)
        ++used_roots[tree.root];
    std::vector<std::pair<const Pack*, const Placement*>> eligible;
    for (const auto& pack : packs_)
      for (const auto& tree : pack.placements) {
        if (used_roots[tree.root] != 1) {
          refuse(pack, tree, "conflicting placement roots");
          continue;
        }
        if (const auto* reason = validate(pack, tree)) {
          refuse(pack, tree, reason);
          continue;
        }
        eligible.emplace_back(&pack, &tree);
        for (const auto& role : tree.roles)
          ++used_nodes[role.node];
      }
    unsigned bound = 0;
    for (const auto& [pack, placement] : eligible) {
      const auto& tree = *placement;
      if (std::any_of(tree.roles.begin(), tree.roles.end(),
              [&](const auto& role) { return used_nodes[role.node] != 1; })) {
        refuse(*pack, tree, "conflicting role nodes");
        continue;
      }
      for (unsigned i = 0; i < tree.roles.size(); ++i)
        draws_.emplace(tree.roles[i].node, Admitted{pack, &tree, i});
      ++bound;
    }
    MW3_LOG(I, "[SCENERY_PACK] %u placements admitted\n", bound);
  }

  bool has_binding(const Node* node, bool facade = false) const {
    const auto* binding = lookup(node);
    return binding && (!facade || binding->part == 1);
  }

  std::optional<Draw> draw(const ::platform::ModelDrawContext& context) const {
    const auto* binding = lookup(static_cast<const Node*>(context.node));
    if (!binding)
      return {};
    const auto& role = binding->placement->roles[binding->part];
    const auto& asset = *binding->pack->resources[role.resource];
    PreparedBatchDraw batch;
    batch.batch = &asset.mesh.batches.front();
    batch.texture = &asset.textures->images[asset.textures->bindings.front()];
    batch.texture_owner = asset.textures;
    batch.world = scenery_placeholder::matrix(context.model_to_world);
    batch.camera = scenery_placeholder::matrix(context.model_to_camera);
    if (binding->part == 1 && context.world_to_camera)
      batch.camera = mw34::donor::product(scenery_placeholder::matrix(context.world_to_camera),
                                       batch.world);
    return Draw{std::move(batch), binding->placement->root, role.slot, binding->part};
  }

  void note(const Draw& draw) {
    if (observed_.emplace(draw.root, draw.part).second)
      MW3_LOG(I, "[SCENERY_PACK] draw root=%u slot=%u role=%u\n",
              draw.root, draw.slot, draw.part);
  }

private:
  static void require(bool condition, const char* reason) {
    if (!condition)
      throw std::runtime_error(reason);
  }

  static std::uint32_t bounded(const Json& value, std::uint32_t maximum) {
    require(value.is_number_unsigned(), "integer field must be unsigned");
    const auto raw = value.get<std::uint64_t>();
    require(raw <= maximum, "integer field exceeds scenery limit");
    return static_cast<std::uint32_t>(raw);
  }

  static Json decode(const std::string& text) {
    std::vector<std::set<std::string>> keys;
    return Json::parse(text, [&](int depth, Json::parse_event_t event, Json& value) {
      require(depth <= 12, "scenery JSON nesting exceeds limit");
      if (event == Json::parse_event_t::object_start)
        keys.emplace_back();
      else if (event == Json::parse_event_t::key)
        require(keys.back().insert(value.get<std::string>()).second,
            "duplicate scenery JSON key");
      else if (event == Json::parse_event_t::object_end)
        keys.pop_back();
      return true;
    });
  }

  static std::string read(const Path& path, std::size_t limit) {
    std::string text, reason;
    if (!mech3::content_io::read_text(path, limit, &text, &reason))
      throw std::runtime_error(reason);
    return text;
  }

  static std::string payload(const Path& root, const Json& files, const std::string& relative,
                             std::size_t limit) {
    require(!relative.empty() && relative.size() <= 160 &&
            relative.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-/.") ==
                std::string::npos, "invalid scenery member path");
    auto path = root;
    std::istringstream parts(relative);
    std::string part;
    while (std::getline(parts, part, '/')) {
      require(!part.empty() && part != "." && part != ".." && part.back() != '.',
          "invalid scenery member path segment");
      path /= part;
      require(!mech3::content_io::is_link(path), "linked scenery member");
    }
    require(relative.back() != '/', "invalid scenery member leaf");
    const auto& entry = files.at(relative);
    const auto size = bounded(entry.at("bytes"), static_cast<std::uint32_t>(limit));
    auto bytes = read(path, size);
    ::platform::integrity::Sha256 digest;
    digest.update(bytes.data(), bytes.size());
    require(bytes.size() == size &&
            digest.hex() == mech3::content_io::lower(entry.at("sha256").get<std::string>()),
        "scenery member size or digest mismatch");
    return bytes;
  }

  static Pack read_pack(const Path& root, std::size_t& budget) {
    require(!mech3::content_io::is_link(root), "linked scenery pack root");
    constexpr char registry_path[] = "scenery/scenery.json";
    const auto manifest = decode(read(root / "pack.json", 1024 * 1024));
    const auto& native = manifest.at("native_payload");
    require(manifest.at("schema_version") == 2 && manifest.at("game_id") == "mw3" &&
            native.at("profile") == "prepared-scenery-v1" &&
            native.at("path_base") == "pack-root" && native.at("registry") == registry_path,
        "unsupported scenery pack profile");
    const auto& files = manifest.at("files");
    require(files.is_object() && files.size() <= 256, "invalid scenery file table");
    const auto registry = decode(payload(root, files, registry_path, 256 * 1024));
    const auto& archive = registry.at("archive");
    require(registry.at("version") == 1 && archive.at("member") == std::string(scenery_placeholder::member) &&
            archive.at("sha256") == std::string(scenery_placeholder::sha256) &&
            archive.at("bytes") == scenery_placeholder::bytes, "unsupported scenery archive pin");
    const auto& geometry = registry.at("resources");
    const auto& placements = registry.at("placements");
    require(geometry.is_array() && geometry.size() <= 77 &&
            placements.is_array() && placements.size() <= 32, "scenery registry exceeds limits");
    Pack pack{manifest.at("id").get<std::string>(), {}, {}};
    require(!pack.id.empty() && pack.id.size() <= 128, "invalid scenery pack ID");
    std::vector<bool> referenced(geometry.size());
    for (const auto& entry : placements) {
      Placement tree{};
      try {
        tree.root = bounded(entry.at("root"), 1048575);
      } catch (const std::exception& problem) {
        MW3_LOG(W, "[SCENERY_PACK] %s placement has no valid root: %s\n",
                pack.id.c_str(), problem.what());
        continue;
      }
      try {
        const auto& roles = entry.at("roles");
        require(roles.is_array() && roles.size() == roles_per_tree, "invalid scenery role count");
        for (unsigned i = 0; i < roles_per_tree; ++i) {
          const auto& role = roles[i];
          const auto resource = bounded(role.at("resource"), 76);
          require(resource < geometry.size(), "unknown scenery resource index");
          tree.roles[i] = {bounded(role.at("node"), 1048575),
                           bounded(role.at("slot"), 65535), resource};
        }
        for (const auto& role : tree.roles)
          if (role.resource < referenced.size())
            referenced[role.resource] = true;
        tree.valid_roles = true;
      } catch (const std::exception&) {
        // Keep the root so duplicate claims are still refused together.
      }
      pack.placements.push_back(std::move(tree));
    }
    pack.resources.resize(geometry.size());
    for (std::size_t index = 0; index < geometry.size(); ++index) {
      if (!referenced[index])
        continue;
      const auto& entry = geometry[index];
      try {
        auto mesh_data = payload(root, files, entry.at("mesh").get<std::string>(),
                                 std::min(max_payload, budget));
        auto tex_data = payload(root, files, entry.at("textures").get<std::string>(),
                                std::min(max_payload, budget - mesh_data.size()));
        const auto payload_size = mesh_data.size() + tex_data.size();
        std::istringstream mesh_stream(std::move(mesh_data)), tex_stream(std::move(tex_data));
        auto mesh = ::platform::prepared::read_mesh(mesh_stream);
        auto textures = ::platform::prepared::read_textures(tex_stream);
        require(mesh.version == 2 && mesh.rig.bones.empty() && mesh.batches.size() == 1 &&
                !mesh.batches[0].vertices.empty() && mesh.batches[0].color >> 24 == 255,
            "scenery requires an opaque single-batch rigid mesh");
        ::platform::prepared::validate_bindings(mesh, textures);
        pack.resources[index] = std::make_shared<Resource>(Resource{std::move(mesh),
            std::make_shared<Textures>(std::move(textures))});
        // Only retained resources count against the shared pack budget.
        budget -= payload_size;
      } catch (const std::exception& problem) {
        MW3_LOG(W, "[SCENERY_PACK] %s resource %zu refused: %s\n",
                pack.id.c_str(), index, problem.what());
      }
    }
    return pack;
  }

  const Node* proven(std::uint32_t index) const {
    if (index >= static_cast<std::uint32_t>(zcls::node_total()))
      return nullptr;
    const auto* node = zcls::node_at(static_cast<std::int32_t>(index));
    if (!node || !epoch_ || node->world_node_proof.epoch != epoch_ ||
        node->world_node_proof.index != index || node->world_node_proof.model != node->model)
      return nullptr;
    return node;
  }

  const char* validate(const Pack& pack, const Placement& placement) const {
    if (!placement.valid_roles)
      return "invalid scenery role record";
    const auto* root = proven(placement.root);
    if (!root || root->model)
      return "unverified tree root or archive";
    std::set<const Node*> visited;
    std::vector<const Node*> pending{root};
    unsigned members = 0;
    while (!pending.empty()) {
      const auto* member = pending.back();
      pending.pop_back();
      if (!member || !visited.insert(member).second || visited.size() > 64 ||
          member->child_count() < 0 || (member->child_count() && !member->children) ||
          pending.size() + static_cast<unsigned>(member->child_count()) > 64)
        return "ambiguous tree hierarchy";
      for (int i = 0; i < member->child_count(); ++i)
        pending.push_back(member->children[i]);
      if (!member->model)
        continue;
      if (++members > scenery_placeholder::slots_per_set)
        return "unexpected modeled tree node";
      if (member->model == zmod::model_at(static_cast<int>(placement.roles[0].slot + 1)))
        continue;
      if (std::none_of(placement.roles.begin(), placement.roles.end(),
                       [&](const auto& role) { return member == proven(role.node); }))
        return "missing or unverified tree role";
    }
    if (members != scenery_placeholder::slots_per_set)
      return "incomplete modeled tree";
    for (unsigned i = 0; i < placement.roles.size(); ++i) {
      const auto& role = placement.roles[i];
      const auto* node = proven(role.node);
      const unsigned part = i == 0 ? 0 : i + 1;
      if (!node || !node->model || !visited.count(node) ||
          node->world_node_proof.model_slot != static_cast<int>(role.slot) ||
          role.slot != placement.roles.front().slot + part ||
          scenery_placeholder::part_for(role.slot) != static_cast<int>(part))
        return "tree role does not match original node and slot";
      if (role.resource >= pack.resources.size() || !pack.resources[role.resource])
        return "missing or invalid replacement resource";
    }
    return nullptr;
  }

  const Admitted* lookup(const Node* node) const {
    if (draws_.empty() || !node || epoch_ != zcls::world_source_epoch() ||
        node->world_node_proof.epoch != epoch_)
      return nullptr;
    const auto found = draws_.find(node->world_node_proof.index);
    if (found == draws_.end())
      return nullptr;
    const auto& tree = *found->second.placement;
    if (proven(tree.roles[found->second.part].node) != node || !proven(tree.root) ||
        std::any_of(tree.roles.begin(), tree.roles.end(),
                    [&](const auto& role) {
                      const auto* current = proven(role.node);
                      return !current ||
                             current->world_node_proof.model_slot != static_cast<int>(role.slot);
                    }))
      return nullptr;
    return &found->second;
  }

  static void refuse(const Pack& pack, const Placement& tree, const char* reason) {
    MW3_LOG(W, "[SCENERY_PACK] %s root=%u stock: %s\n", pack.id.c_str(), tree.root, reason);
  }

  std::vector<Pack> packs_;
  std::map<std::uint32_t, Admitted> draws_;
  std::set<std::pair<std::uint32_t, unsigned>> observed_;
  std::uint64_t epoch_ = 0;
};

} // namespace cc_mw3_re
