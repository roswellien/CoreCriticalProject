#pragma once

#include "frontend/core_critical/renderer/geometry/resource.hpp"
#include "platform/render3d.h"

#include <cstddef>
#include <memory>
#include <vector>

namespace zcls {
struct Node;
}
namespace zmod {
struct Material;
struct Model;

struct RigidGeometryEligibility {
    bool overlay{};
    bool second_pass{};
    float opacity{1.f};
};

struct RegisteredRigidSource {
    std::shared_ptr<const cc::geometry::Resource> resource;
    std::vector<const Material *> original_materials;
};

bool rigid_source_supported(const Model &model, const RigidGeometryEligibility &eligibility);
std::size_t preflight_rigid_source_bytes(const Model &model);
RegisteredRigidSource register_rigid_source(const Model &model);
std::vector<cc::geometry::Material> copy_rigid_materials(
    const Model &model, const cc::geometry::Resource &resource);

// The renderer context and fog for the node on top of the matrix stack, as
// submit_geometry builds them. The node may have no model (#971).
platform::ModelDrawContext current_model_context(zcls::Node &node);
cc::geometry::Fog current_geometry_fog();

// Synchronous rendering handoff. True only after an owned submission succeeds.
bool submit_geometry(zcls::Node &node);
// Ours (#1003, prototype): the carved wall part of a draw-only refined
// terrain model (gmod_detail.cpp) through the GPU path, also in legacy mode.
// `walls` holds those triangles and `resource` their registered geometry.
// #1006: `slot_heights` gives, per material slot, the height image of a
// ground patch slot to tessellate, or -1 (see ModelDrawContext).
bool submit_detail_walls(zcls::Node &node, const Model &walls,
                         const std::shared_ptr<const cc::geometry::Resource> &resource,
                         const std::vector<int32_t> &slot_heights);
} // namespace zmod
