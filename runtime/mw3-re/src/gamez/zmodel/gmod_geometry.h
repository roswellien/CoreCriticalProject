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
std::size_t preflight_rigid_source_bytes(const Model &model, bool include_normal_indices = true);
RegisteredRigidSource register_rigid_source(const Model &model, bool include_normal_indices = true);
std::vector<cc::geometry::Material> copy_rigid_materials(const Model &model,
                                                         const cc::geometry::Resource &resource,
                                                         bool raw_alpha = false);

// The renderer context and fog for the node on top of the matrix stack, as
// submit_geometry builds them. The node may have no model (#971).
platform::ModelDrawContext current_model_context(zcls::Node &node);
// The same for `model` drawn at that node, which may be another model than
// the node's own (ours, #1003: the carved walls of a terrain model).
platform::ModelDrawContext current_model_context(zcls::Node &node, const Model *model);
cc::geometry::Fog current_geometry_fog();

// Synchronous rendering handoff. True only after an owned submission succeeds.
// When non-null and not in legacy mode, `cpu_diagnostic` receives the primary
// CPU fallback reason and interned node name ID recorded for this invocation.
std::vector<cc::geometry::TransparentPiece>
measure_transparent_geometry(Model &model, const cc::geometry::Resource &resource, uint32_t mask,
                             bool cross_check = false, bool alpha_perspective = false);
bool submit_geometry(zcls::Node &node, platform::CpuDrawDiagnostic *cpu_diagnostic = nullptr,
                     uint32_t mask = 0);
// Ours (#1003, prototype): the carved wall part of a draw-only refined
// terrain model (gmod_detail.cpp) through the GPU path, also in legacy mode.
// `walls` holds those triangles and `resource` their registered geometry.
bool submit_detail_walls(zcls::Node &node, const Model &walls,
                         const std::shared_ptr<const cc::geometry::Resource> &resource);
} // namespace zmod
