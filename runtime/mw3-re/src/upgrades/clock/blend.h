#pragma once

// Ours (BT-49, docs/fixed-clock.md): under the fixed clock, the drawing shows the world between its last two steps.
// After each step every live object3d's local matrix and camera's place is kept; before the drawing the ones that moved take
// prev + (cur - prev) x alpha and their subtrees' world matrices are marked stale; after it the step's matrices go
// back, stale again, so no step reads a drawn one. Smoke and sparks keep their own last position (gmod_puff).
namespace zcls {
struct Node;
}

namespace fclock {

void blend_snapshot();           // after a step
void blend_apply(float alpha);   // before the drawing; alpha < 0 draws the steps as they are
void blend_restore();            // after the drawing, before the next step
bool blend_applied();            // between the two (the steps check it is never so)
// Ours (BT-50): a node the drawing changes beyond the blend (the aim preview). blend_hold gives its own place (as the
// blend keeps it: an object3d's local matrix, a camera's place and angles), kept for blend_restore to put back;
// blend_held records it as changed and marks its world stale. Only while a blend is applied.
float* blend_hold(zcls::Node* n);
void blend_held(zcls::Node* n);
void blend_forget();             // a mission entered: nothing to blend from

}  // namespace fclock
