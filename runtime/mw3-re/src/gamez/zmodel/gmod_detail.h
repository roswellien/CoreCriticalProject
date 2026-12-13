#pragma once

#include <cstdint>
#include <vector>

// Ours (#1003, prototype): carved, draw-only terrain walls for the model draw.
//
// The renderer may hold a refined mesh for a terrain model
// (cc::geometry::TerrainDetail, from --cc-terrain-detail) in which some source
// polygons are flagged as carved. draw_model then hands those polygons'
// refined triangles to the GPU geometry path and draws every other polygon
// from the game's own model, as before. node->model is never changed, so
// ground height, shots, collision and craters keep using the original data,
// and the CPU draw keeps the original polygons, materials and baked light.
//
// The carved walls are dropped for good, and the whole original drawn again,
// as soon as the source model differs from what they were built from: a crater
// has cut it (docs/craters.md), or anything else has changed its arrays. They
// are also not drawn when the GPU path cannot take them (no GPU model path,
// the far plane); then the whole original model draws.
//
// #1006: with ground tessellation on (Render3D::tessellated_ground), the
// sidecar's ground patch polygons go to the GPU path the same way, in
// material slots of their own that the renderer tessellates and displaces;
// otherwise they draw from the game's own model like any other polygon.

namespace zcls {
struct Node;
}

namespace zmod {

// With the model view loaded: hands the node's carved wall triangles to the
// GPU path (and, with ground tessellation, its ground patches). Returns, per
// source polygon, 1 for the polygons the GPU now draws
// (the CPU draw must skip them), or nullptr when nothing was handed over and
// the whole original model is to be drawn.
const std::vector<uint8_t> *draw_detail_walls_on_gpu(zcls::Node &node);

} // namespace zmod
