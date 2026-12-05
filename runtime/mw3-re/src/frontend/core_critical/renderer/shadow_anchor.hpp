#pragma once

#include <cstddef>

// Which camera a scene batch's sun-shadow map follows.
//
// MW3 may end a scene between the terrain and the mechs, so one frame reaches
// the renderer as several BeginScene/EndScene batches, and the shadow map is
// prepared once per batch. The map should cover the region around the world
// camera and hold every nearby caster, and the batches that cannot provide
// that should sample the latest map instead.
//
// A world batch has a world receiver: a lit TL draw or a lit GPU world draw
// (terrain). Its camera is the world camera. An objects-only batch has only
// lit GPU object draws (mechs, props, the damage schematic's mech). Building a
// map from such a batch's own view makes its mech the only caster in its own
// map and shades the mech with its own shadow, which the legacy route never
// shows (#788). This class decides, per batch, between reusing the latest map
// and building one, and from which camera.
namespace mw34::sun {

class ShadowAnchor {
public:
  enum class Batch {
    no_view,       // no lit draw that carries a camera
    world,         // a lit TL draw or a lit GPU world draw
    objects_only,  // only lit GPU object draws
  };
  enum class Action {
    reuse,              // sample the latest map, if it is recent enough
    build_own_view,     // build a map around this batch's own camera
    build_world_view,   // build a map around the remembered world camera
  };

  // What one draw of the batch can say about the camera.
  enum class DrawRole {
    none,         // unlit, or a sky/haze draw whose view apply_atmosphere borrowed
    tl_receiver,  // a lit TL draw: carries the world camera directly
    gpu_world,    // a lit GPU world draw (terrain)
    gpu_object,   // a lit GPU object draw (mech, prop)
  };
  static constexpr std::size_t kNoDraw = ~std::size_t{0};
  struct ViewChoice {
    Batch batch = Batch::no_view;
    std::size_t draw = kNoDraw;  // the draw whose camera the batch uses
  };

  // One draw's role from what the renderer knows about it. sky is the role
  // apply_atmosphere gave the draw (0 for none); such draws carry a view
  // borrowed from a nearby receiver, often a mech, so they are ignored.
  static DrawRole role_for(bool lit, unsigned sky, bool has_tl_view, bool is_model,
                           bool is_world_model) {
    if (!lit || sky != 0)
      return DrawRole::none;
    if (has_tl_view)
      return DrawRole::tl_receiver;
    if (is_model)
      return is_world_model ? DrawRole::gpu_world : DrawRole::gpu_object;
    return DrawRole::none;
  }

  // The first TL receiver wins wherever it is; otherwise the first GPU world
  // draw with a usable view, then the first GPU object draw with one.
  // role_of(i) gives draw i's role; model_view_ok(i) says whether GPU model
  // draw i has a usable camera (a degenerate transform has none), and is
  // asked only for model draws that could still be chosen.
  template <class RoleOf, class ModelViewOk>
  static ViewChoice choose_view(std::size_t count, RoleOf role_of, ModelViewOk model_view_ok) {
    ViewChoice world_model, object_model;
    for (std::size_t i = 0; i < count; ++i) {
      const DrawRole role = role_of(i);
      if (role == DrawRole::tl_receiver)
        return {Batch::world, i};
      const bool world_candidate = role == DrawRole::gpu_world && world_model.draw == kNoDraw;
      const bool object_candidate = role == DrawRole::gpu_object &&
                                    world_model.draw == kNoDraw && object_model.draw == kNoDraw;
      if (world_candidate && model_view_ok(i))
        world_model = {Batch::world, i};
      if (object_candidate && model_view_ok(i))
        object_model = {Batch::objects_only, i};
    }
    return world_model.draw != kNoDraw ? world_model : object_model;
  }

  // A remembered world camera and a reused map stay valid for this many later
  // batches, the same window the renderer allows for reusing a map.
  static constexpr unsigned kRecentScenes = 8;

  // Once per batch, before choose().
  void begin_scene() {
    if (scenes_since_world_ != kNever)
      ++scenes_since_world_;
  }

  Action choose(Batch batch) {
    switch (batch) {
    case Batch::no_view:
      return Action::reuse;
    case Batch::world:
      // The caller remembers this batch's camera as the world camera.
      scenes_since_world_ = 0;
      world_view_has_map_ = false;
      return Action::build_own_view;
    case Batch::objects_only:
      break;
    }
    const bool world_is_recent = scenes_since_world_ <= kRecentScenes;
    if (!world_is_recent)
      return Action::build_own_view;  // a GPU-only view with no world batch
    // The world batch, or an earlier objects-only batch around its camera,
    // already built a map: take it. Otherwise this batch's casters are the
    // only ones near the world camera, so they go into a map around it,
    // which the next world batch samples if it has no casters of its own.
    return world_view_has_map_ ? Action::reuse : Action::build_world_view;
  }

  // After a batch built a map (it had casters in the region).
  void map_built(Action action) {
    if (action == Action::build_world_view || scenes_since_world_ == 0)
      world_view_has_map_ = true;
  }

private:
  static constexpr unsigned kNever = ~0u;
  // Batches since the last world batch; kNever before the first one.
  unsigned scenes_since_world_ = kNever;
  // Whether a map was built around the remembered world camera since then.
  bool world_view_has_map_ = false;
};

}  // namespace mw34::sun
