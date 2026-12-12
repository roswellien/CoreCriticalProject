#include "gamez/zmodel/gmod_cockpit.h"

#include "gamez/zclass/cls_node.h"
#include "gamez/zimage/zimg_texture.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_draw.h"
#include "gamez/zmodel/gmod_geometry.h"
#include "gamez/zmodel/gmod_matl.h"
#include "gamez/zvideo/zvid_ddd3d.h"

namespace zmod {
namespace {

// The node flag render_object3d tests before it draws a node (camera.cpp:181).
constexpr uint32_t kActive = 4;

// The cockpit's damage nodes and screen animations, by their names in every
// stock cockpit tree (runtime/mw3-re/docs/cockpit-damage.md).
constexpr const char *kCrackNodes[3] = {"crack01", "crack02", "crack03"};
constexpr const char *kDingNodes[3] = {"ding01", "ding02", "ding03"};
constexpr const char *kPaneNodes[3] = {"hcrack01", "hcrack02", "hcrack03"};
constexpr const char *kScreenNodes[3] = {"cpit_ania", "cpit_anib", "cpit_anic"};

// A node draws only when it and every ancestor up to the cockpit root are
// active; cpit_effects_explosion toggles exactly these flags.
bool active_up_to(const zcls::Node *node, const zcls::Node *root) {
    for (unsigned depth = 0; node && depth < 64; ++depth) {
        if (!(node->flags() & kActive))
            return false;
        if (node == root)
            return true;
        if (node->parent_count() < 1 || !node->parents)
            return false;
        node = node->parents[0];
    }
    return false;
}

// The first polygon's material: the picture a crack, ding or screen node draws.
Material *first_material(const zcls::Node *node) {
    if (!node || !node->model || !node->model->polygons || node->model->count(0x10) == 0)
        return nullptr;
    return node->model->polygons[0].material;
}

platform::CockpitNativeTexture native_texture(const zimg::TextureEntry *entry) {
    if (!entry || !entry->surface)
        return {};
    const auto &texture = *static_cast<const zvid::D3DTexture *>(entry->surface);
    if (texture.handle < 0)
        return {};
    return {texture.handle, uint8_t(texture.address_u), uint8_t(texture.address_v)};
}

} // namespace

platform::CockpitLiveState read_cockpit_live_state(zcls::Node &root) {
    platform::CockpitLiveState live;
    for (unsigned slot = 0; slot < 3; ++slot) {
        const auto *crack = zcls::node_find_in_tree(&root, kCrackNodes[slot]);
        live.cracks[slot] = crack && active_up_to(crack, &root);
        if (const auto *material = first_material(crack))
            live.crack_textures[slot] = native_texture(material->texture);
        const auto *ding = zcls::node_find_in_tree(&root, kDingNodes[slot]);
        live.dings[slot] = ding && active_up_to(ding, &root);
        const auto *pane = zcls::node_find_in_tree(&root, kPaneNodes[slot]);
        live.hcracks[slot] = pane && active_up_to(pane, &root);
        if (const auto *material = first_material(ding))
            live.ding_textures[slot] = native_texture(material->texture);
    }
    // The screen cycles are set up by the mission-launch scripts after
    // _hud.flt loads (mission_launch.cpp:173-188), so they are looked up on
    // every draw rather than cached. Only a screen that would be drawn steps,
    // as its native polygon would; material_cycle steps at most once a frame
    // and never in a photo draw. It is original game code and runs here in
    // the game's own floating-point state.
    for (unsigned index = 0; index < 3; ++index) {
        auto *screen = zcls::node_find_in_tree(&root, kScreenNodes[index]);
        if (!screen || !active_up_to(screen, &root))
            continue;
        auto *material = first_material(screen);
        // CycleTextureSetOn sets flag 4 and the cycle (cockpit-damage.md:66-72);
        // a zero count would divide by zero in material_cycle.
        if (!material || !(material->flags & 4) || !material->cycle ||
            material->cycle->texture_count == 0 || !material->cycle->textures)
            continue;
        material_cycle(*material);
        live.screen_textures[screen_slot_for(index)] = native_texture(material->texture);
    }
    return live;
}

bool draw_prepared_cockpit(zcls::Node &root) {
    // Only the tree hud_model loaded can be a cockpit root; everything else,
    // and every renderer without a loaded cockpit for it, stops at this test.
    if (!root.loaded_as_cockpit)
        return false;
    auto *renderer = zvid::render3d();
    if (!renderer || renderer->geometry_mode() == cc::geometry::Mode::legacy ||
        !renderer->wants_prepared_cockpit(&root))
        return false;
    // As draw_model does for an ordinary model: below() is the root's
    // model-to-world and the new top its model-to-camera.
    zmth::Mat34 local;
    zmth::push(&local);
    struct MatrixScope {
        ~MatrixScope() { zmth::pop(); }
    } matrix_scope;
    zmth::load_model_view();
    const auto context = current_model_context(root);
    const auto fog = current_geometry_fog();
    const auto live = read_cockpit_live_state(root);
    return zvid::submit_prepared_cockpit_for_current_view(renderer, context, fog, live);
}

} // namespace zmod
