#pragma once

// Ours (#1003, prototype): draw-only refined terrain for the model draw.
//
// The renderer may hold a refined mesh for a terrain model
// (cc::geometry::TerrainDetail, from --cc-terrain-detail). draw_model then
// draws a separate, owned copy of the model built from that mesh: same
// header, same materials, priorities and polygon flags, more and smaller
// triangles. node->model is never replaced, so ground height, shots,
// collision and craters keep using the original data.
//
// The copy's carved wall triangles go to the GPU geometry path
// (draw_detail_walls_on_gpu) and the CPU draws only the rest of the copy, which
// fits the original draw buffers. When the GPU path cannot take them (no GPU
// models, the far plane), the node's original model is drawn instead.
//
// The copy is dropped for good, and the original drawn again, as soon as the
// source model differs from what the copy was built from: a crater has cut it
// (docs/craters.md), or anything else has changed its arrays.

namespace zcls {
struct Node;
}

namespace zmod {
struct Model;

// The model draw_model should transform, light and draw for this node: the
// refined copy when there is one for the node's current model, else the
// node's own model.
Model &drawn_model(zcls::Node &node);

// After drawn_model chose the refined copy, with the model view loaded:
// hands the copy's carved wall triangles to the GPU path. Returns the rest of
// the copy for the CPU draw when the walls were taken, else nullptr (draw the
// node's original model).
Model *draw_detail_walls_on_gpu(zcls::Node &node);

} // namespace zmod
