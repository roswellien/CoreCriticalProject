#include <cfenv>

// Authored camera inputs: no game installation or original data is needed.
platform::DrawnCamera camera_history_fixture(unsigned role = 0, float x = 0) {
  platform::DrawnCamera camera;
  camera.context = 0x100000001ULL;
  camera.node = 0x200000001ULL + role;
  camera.data = 0x300000001ULL + role;
  camera.window = 0x400000001ULL + role;
  camera.view.present = true;
  camera.view.purpose = role ? platform::ProducerPurpose::WorldZoom
                             : platform::ProducerPurpose::MainWorld;
  camera.view.mission_epoch = 1;
  camera.view.projection.near_z = 1;
  camera.view.projection.far_z = 1000;
  camera.view.projection.fx = camera.view.projection.fy = 16;
  camera.view.projection.cx = camera.view.projection.cy = 16;
  camera.view.camera_rect_available = true;
  camera.view.camera_rect = {0, 0, 32, 32};
  for (unsigned axis = 0; axis < 3; ++axis) {
    camera.view.camera[axis * 4] = 1;
    camera.inverse[axis * 4] = std::bit_cast<std::uint32_t>(1.f);
  }
  camera.view.camera[9] = x;
  camera.inverse[9] = std::bit_cast<std::uint32_t>(-x);
  return camera;
}

void check_drawn_camera_history() {
  using namespace mw34::temporal;
  DrawnFrame frame;
  History history;
  const auto complete = [&](DrawnFrame::Packet packet) {
    observe_packet(history, packet, 7, 8, {32, 32, 32, 32, 16, 16});
    history.complete(packet.frame, 7);
  };
  const View main{0x100000001ULL, 0x200000001ULL, 0x300000001ULL, 0};
  const View zoom{0x100000001ULL, 0x200000002ULL, 0x300000002ULL, 1};
  for (unsigned number = 1; number <= 4; ++number) {
    frame.begin(42, 1);
    auto camera = camera_history_fixture(0, number * .25f);
    frame.observe(camera);
    frame.observe(camera);  // identical repeat of the same role is accepted
    auto auxiliary = camera_history_fixture(0, 999);
    auxiliary.view.purpose = platform::ProducerPurpose::Original;
    frame.observe(auxiliary);  // an auxiliary walk cannot replace or poison the main view
    if (number != 3) {
      auto zoom_cam = camera_history_fixture(1, 10 + number);
      frame.observe(zoom_cam);
      frame.observe(zoom_cam);  // identical zoom repeat is accepted
    }
    require(history.completed_frame() == number - 1, "camera-clock advanced during a world walk");
    auto packet = frame.finish();
    camera.view.camera[9] = 999;  // neither the collector nor the worker may borrow this storage
    std::exception_ptr failure;
    std::thread worker([&, packet] {
      try { complete(packet); } catch (...) { failure = std::current_exception(); }
    });
    worker.join();
    if (failure) std::rethrow_exception(failure);
    require(history.completed_frame() == number, "camera-clock missed a drawn frame");
    const auto& pair = history.pairs().at(main);
    require(std::bit_cast<float>(pair.current->camera[9]) == number * .25f,
            "camera-owned snapshot was overwritten by an auxiliary or later camera");
    if (number == 1)
      require(!pair.valid() && pair.reset == Reset::first, "camera-first frame reused history");
    else {
      require(pair.valid() && pair.previous->frame == number - 1 &&
                  std::bit_cast<float>(pair.previous->camera[9]) == (number - 1) * .25f,
              "camera-previous is not the previous drawn frame");
      if (number == 2)
        require(history.pairs().at(zoom).valid() &&
                    std::bit_cast<float>(history.pairs().at(zoom).previous->camera[9]) == 11,
                "camera-view separation mixed main and zoom");
      if (number == 4)
        require(!history.pairs().at(zoom).valid(), "camera-zoom opening reused closed-window history");
    }
  }
  bool duplicate_rejected = false;
  try { (void)frame.finish(); } catch (const std::runtime_error&) { duplicate_rejected = true; }
  require(duplicate_rejected, "camera-clock accepted a duplicate frame completion");

  // prepare() keeps the scope active and leaves the completed clock unchanged
  // until commit(), so an intervening failure can still abort() cleanly.
  const auto before_prepare = frame.completed_frame();
  frame.begin(42, 1);
  frame.observe(camera_history_fixture());
  const auto prepared_abort = frame.prepare();
  require(prepared_abort.frame == before_prepare + 1 && frame.active() &&
              frame.completed_frame() == before_prepare,
          "camera-prepare advanced clock or closed active scope early");
  require(frame.abort().frame == 0 && !frame.active() &&
              frame.completed_frame() == before_prepare,
          "camera-abort after prepare advanced clock or stayed active");
  frame.begin(42, 1);
  frame.observe(camera_history_fixture());
  const auto prepared_commit = frame.prepare();
  require(prepared_commit.frame == before_prepare + 1 && frame.active(),
          "camera-prepare after abort lost frame sequence");
  frame.commit();
  require(!frame.active() && frame.completed_frame() == before_prepare + 1,
          "camera-commit did not advance producer clock once");
  complete(prepared_commit);

  DrawnFrame base_frame;
  base_frame.begin(42, 1);
  auto base = snapshot(camera_history_fixture(), base_frame.finish(), 0);
  base.target = 7; base.attachment = 8; base.sizes = {32, 32, 32, 32, 16, 16};
  const auto rejects = [&](const char* name, const std::function<void(Snapshot&)>& change,
                           bool invalid = false) {
    History changed;
    changed.observe(std::make_shared<const Snapshot>(base));
    changed.complete(1, 7);
    auto next = base;
    next.frame = 2;
    change(next);
    changed.observe(std::make_shared<const Snapshot>(next));
    changed.complete(2, next.target);
    for (const auto& [view, pair] : changed.pairs())
      require(!pair.valid(), name);
    if (invalid)
      require(changed.last_reset() == Reset::invalid && changed.pairs().empty(), name);
    std::fprintf(stderr, "camera-reset: %s passed\n", name);
  };
  rejects("context", [](auto& s) { ++s.view.context; });
  rejects("view", [](auto& s) { ++s.view.node; });
  rejects("camera-data", [](auto& s) { ++s.view.data; });
  rejects("projection", [](auto& s) { s.projection[1] *= 2; });
  rejects("viewport", [](auto& s) { ++s.viewport; });
  rejects("rectangle", [](auto& s) { --s.viewport_rect[2]; });
  rejects("guest-size", [](auto& s) { ++s.sizes[0]; });
  rejects("output-size", [](auto& s) { ++s.sizes[2]; });
  rejects("internal-size", [](auto& s) { ++s.sizes[4]; });
  rejects("target", [](auto& s) { ++s.target; });
  rejects("attachment", [](auto& s) { ++s.attachment; });
  rejects("mission-load", [](auto& s) { ++s.load_epoch; });
  rejects("reset-epoch", [](auto& s) { ++s.reset_epoch; });
  rejects("cut-epoch", [](auto& s) { ++s.camera_epoch; });
  rejects("controller", [](auto& s) { ++s.controller; });
  rejects("mode", [](auto& s) { ++s.mode; });
  rejects("position-cut", [](auto& s) { s.camera[9] = std::bit_cast<std::uint32_t>(51.f); });
  rejects("turn-cut", [](auto& s) { s.camera[0] = s.camera[8] = std::bit_cast<std::uint32_t>(-1.f); });
  rejects("roll-cut", [](auto& s) { s.camera[0] = s.camera[4] = std::bit_cast<std::uint32_t>(-1.f); });
  rejects("invalid-camera", [](auto& s) { s.camera[0] = 0x7fc00000; }, true);
  rejects("missing-matrix", [](auto& s) { s.inverse = {}; }, true);
  rejects("invalid-projection", [](auto& s) { s.projection[0] = 0; }, true);
  rejects("missing-window", [](auto& s) { s.viewport = 0; }, true);

  frame.begin(42, 1);
  frame.observe(camera_history_fixture(1));
  complete(frame.finish());
  require(history.last_reset() == Reset::missing && history.pairs().empty(),
          "camera-missing frame retained valid history");

  // Duplicate same-role world walks with any semantic disagreement must
  // invalidate the entire frame with Reset::ambiguous (for both main and zoom).
  for (unsigned role : {0u, 1u}) {
    const auto check_ambiguous = [&](const char* name,
                                     const std::function<void(platform::DrawnCamera&)>& mutate) {
      DrawnFrame dup_frame;
      History dup_history;
      dup_frame.begin(42, 1);
      auto first_main = camera_history_fixture(0, 1.f);
      auto first_zoom = camera_history_fixture(1, 10.f);
      dup_frame.observe(first_main);
      if (role == 1u) dup_frame.observe(first_zoom);
      auto conflicting = role == 0u ? first_main : first_zoom;
      mutate(conflicting);
      dup_frame.observe(conflicting);
      auto packet = dup_frame.finish();
      observe_packet(dup_history, packet, 7, 8, {32, 32, 32, 32, 16, 16});
      dup_history.complete(packet.frame, 7);
      require(dup_history.pairs().empty() && dup_history.last_reset() == Reset::ambiguous, name);
    };
    check_ambiguous("duplicate-context", [](auto& c) { ++c.context; });
    check_ambiguous("duplicate-node", [](auto& c) { ++c.node; });
    check_ambiguous("duplicate-data", [](auto& c) { ++c.data; });
    check_ambiguous("duplicate-window", [](auto& c) { ++c.window; });
    check_ambiguous("duplicate-camera", [](auto& c) { c.view.camera[9] = 999.f; });
    check_ambiguous("duplicate-inverse",
                    [](auto& c) { c.inverse[9] = std::bit_cast<std::uint32_t>(-999.f); });
    check_ambiguous("duplicate-projection", [](auto& c) { c.view.projection.fx *= 2.f; });
    check_ambiguous("duplicate-projection-near-scale",
                    [](auto& c) { c.view.projection.fx_near = 2.f; });
    check_ambiguous("duplicate-clip-near", [](auto& c) { c.view.clip_near = 2.f; });
    check_ambiguous("duplicate-camera-rect", [](auto& c) { --c.view.camera_rect.width; });
    check_ambiguous("duplicate-canvas-rect", [](auto& c) {
      c.view.canvas_available = true;
      c.view.canvas = {0, 0, 16, 16};
    });
    check_ambiguous("duplicate-mission-epoch", [](auto& c) { ++c.view.mission_epoch; });
    check_ambiguous("duplicate-cut-epoch", [](auto& c) { ++c.cut_epoch; });

    auto zero_camera = camera_history_fixture(role);
    zero_camera.view.projection.cx = 0.f;
    DrawnFrame zero_frame;
    zero_frame.begin(42, 1);
    zero_frame.observe(zero_camera);
    zero_camera.view.projection.cx = -0.f;
    zero_frame.observe(zero_camera);
    require(zero_frame.finish().reset == Reset::ambiguous,
            "duplicate projection comparison lost signed-zero bits");

    // Even invalid captured values must not perform arithmetic on the guest
    // thread. History's finite check can reject them after collection.
    for (int rounding : {FE_DOWNWARD, FE_UPWARD}) {
      auto nonfinite = camera_history_fixture(role);
      nonfinite.view.projection.fx = std::bit_cast<float>(0x7f800001u);
      DrawnFrame nonfinite_frame;
      nonfinite_frame.begin(42, 1);
      std::fenv_t saved;
      require(std::feholdexcept(&saved) == 0, "cannot preserve duplicate-camera FP fixture");
      const bool rounding_set = std::fesetround(rounding) == 0;
      std::feraiseexcept(FE_DIVBYZERO);
      const int before = std::fetestexcept(FE_ALL_EXCEPT);
      nonfinite_frame.observe(nonfinite);
      nonfinite_frame.observe(nonfinite);
      const int after = std::fetestexcept(FE_ALL_EXCEPT);
      const int after_rounding = std::fegetround();
      const bool restored = std::fesetenv(&saved) == 0;
      require(restored && rounding_set && before == after && after_rounding == rounding,
              "duplicate projection comparison changed guest FP state");
      require(nonfinite_frame.finish().reset == Reset::none,
              "identical nonfinite capture was treated as an ambiguous walk");
    }
  }
  std::fprintf(stderr, "camera-reset: duplicate same-role ambiguity passed\n");
  frame.begin(42, 1);
  frame.observe(camera_history_fixture());
  const auto before_abort = history.completed_frame();
  require(frame.finish(false).frame == 0 && frame.completed_frame() == before_abort,
          "camera-aborted draw consumed a producer frame");
  history.invalidate(Reset::external_write);
  history.discard();
  require(history.completed_frame() == before_abort && history.pairs().empty(),
          "camera-aborted draw advanced history");
  for (auto reason : {Reset::invalid, Reset::external_write}) {
    frame.begin(42, 1);
    frame.observe(camera_history_fixture());
    frame.invalidate(reason);
    frame.invalidate(Reset::transition);
    history.invalidate(reason);
    history.invalidate(Reset::transition);
    frame.observe(camera_history_fixture());
    complete(frame.finish());
    require(history.pairs().empty() && history.last_reset() == reason,
            "camera-poisoned frame recovered from a later valid camera");
  }
  for (bool during_draw : {false, true}) {
    if (!during_draw) frame.invalidate(Reset::transition);
    frame.begin(42, 1);
    frame.observe(camera_history_fixture());
    if (during_draw) frame.invalidate(Reset::transition);
    history.invalidate(Reset::transition);
    complete(frame.finish());
    require(history.pairs().size() == 1 && history.pairs().at(main).current &&
                !history.pairs().at(main).valid() &&
                history.last_reset() == Reset::transition,
            "camera-transition discarded the first current camera");
    frame.begin(42, 1);
    frame.observe(camera_history_fixture());
    complete(frame.finish());
    require(history.pairs().at(main).valid(), "camera-transition delayed the second valid frame");
  }
#ifndef MW3_PACKAGE_BUILD
  // Strong exception guarantee: an allocation failure while building the next
  // pair map after prior live pairs and >=2 pending views must preserve clock,
  // prior pairs, pending views, and reset fields, and retrying the same
  // prepared packet must succeed.
  {
    DrawnFrame strong_frame;
    History strong_history;
    for (unsigned number = 1; number <= 2; ++number) {
      strong_frame.begin(42, 1);
      strong_frame.observe(camera_history_fixture(0, number + 0.25f));
      strong_frame.observe(camera_history_fixture(1, 10.f + number));
      const auto packet = strong_frame.finish();
      observe_packet(strong_history, packet, 7, 8, {32, 32, 32, 32, 16, 16});
      strong_history.complete(packet.frame, 7);
    }
    require(strong_history.completed_frame() == 2 && strong_history.pairs().size() == 2 &&
                strong_history.pairs().at(main).valid() &&
                strong_history.pairs().at(zoom).valid() &&
                strong_history.last_reset() == Reset::none,
            "camera-strong-guarantee fixture did not establish live pairs");

    strong_frame.begin(42, 1);
    strong_frame.observe(camera_history_fixture(0, 3.25f));
    strong_frame.observe(camera_history_fixture(1, 13.f));
    const auto packet3 = strong_frame.prepare();
    observe_packet(strong_history, packet3, 7, 8, {32, 32, 32, 32, 16, 16});
    require(strong_history.pending(), "camera-strong-guarantee did not stage pending views");

    bool alloc_failed = false;
    {
      detail::ScopedPairAllocFail fail_second_pair(2);
      try {
        strong_history.complete(packet3.frame, 7);
      } catch (const std::bad_alloc&) {
        alloc_failed = true;
      }
    }
    require(alloc_failed, "camera-strong-guarantee did not hit injected allocation failure");
    require(strong_history.completed_frame() == 2,
            "camera-strong-guarantee advanced clock on failed completion");
    require(strong_history.pending(),
            "camera-strong-guarantee cleared pending views on failed completion");
    require(strong_history.last_reset() == Reset::none &&
                std::strcmp(strong_history.disagreement(), "none") == 0,
            "camera-strong-guarantee altered reset fields on failed completion");
    require(strong_history.pairs().size() == 2 &&
                strong_history.pairs().at(main).valid() &&
                strong_history.pairs().at(main).current->frame == 2 &&
                std::bit_cast<float>(strong_history.pairs().at(main).current->camera[9]) == 2.25f &&
                strong_history.pairs().at(zoom).valid() &&
                strong_history.pairs().at(zoom).current->frame == 2 &&
                std::bit_cast<float>(strong_history.pairs().at(zoom).current->camera[9]) == 12.f,
            "camera-strong-guarantee lost prior live pairs on failed completion");

    // Retrying the exact same prepared packet must now succeed cleanly.
    observe_packet(strong_history, packet3, 7, 8, {32, 32, 32, 32, 16, 16});
    strong_history.complete(packet3.frame, 7);
    strong_frame.commit();
    require(strong_history.completed_frame() == 3 && !strong_history.pending() &&
                strong_history.last_reset() == Reset::none &&
                strong_history.pairs().size() == 2 &&
                strong_history.pairs().at(main).valid() &&
                strong_history.pairs().at(main).previous->frame == 2 &&
                std::bit_cast<float>(strong_history.pairs().at(main).current->camera[9]) == 3.25f &&
                strong_history.pairs().at(zoom).valid() &&
                strong_history.pairs().at(zoom).previous->frame == 2 &&
                std::bit_cast<float>(strong_history.pairs().at(zoom).current->camera[9]) == 13.f,
            "camera-strong-guarantee retry of same prepared packet did not succeed");
  }
#endif
  std::fprintf(stderr, "camera-history: drawn clock, owned worker packet and reset controls passed\n");

  // ModelHistory unit regressions (P3a): non-finite pose poisoning,
  // reject_pending, one-frame absence, isolated key fields, bone_count_mismatch.
  {
    auto make_key = [](std::uint64_t life = 10u, std::uint32_t serial = 1u,
                       std::uint64_t load_epoch = 1u) {
      ModelObjectKey k{};
      k.view_role = 0u;
      k.kind = 2u;
      k.node = 0x5000u;
      k.node_life = life;
      k.node_serial = serial;
      k.source_revision = 1u;
      k.load_epoch = load_epoch;
      k.geometry_key = 0x6000u;
      k.geometry_hash = 0x7000u;
      k.model_ptr = 0x8000u;
      k.sub_index = 0u;
      return k;
    };
    const std::array<float, 12> w1{1.f, 0.f, 0.f, 1.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 20.f};
    const std::array<float, 12> w2{1.f, 0.f, 0.f, 2.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 20.f};
    const std::array<float, 12> w3{1.f, 0.f, 0.f, 3.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 20.f};
    std::array<float, 12> w_nan = w2;
    w_nan[3] = std::numeric_limits<float>::quiet_NaN();
    mw34::skinning::Bone b_ok{};
    b_ok.world = {1.f, 0.f, 0.f, 0.5f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    b_ok.normal = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    mw34::skinning::Bone b_nan = b_ok;
    b_nan.world[3] = std::numeric_limits<float>::infinity();
    const std::array<mw34::skinning::Bone, 1> bones_ok{b_ok};
    const std::array<mw34::skinning::Bone, 1> bones_nan{b_nan};
    const std::array<mw34::skinning::Bone, 2> bones_two{b_ok, b_ok};
    const std::array<bool, 2> main_active{true, false};
    ModelLookupStatus st{};

    // 1. Finite then non-finite world pose poisons pending and commit drops key.
    {
      ModelHistory mh;
      const auto k = make_key(101u);
      require(mh.observe_and_lookup(k, w1, {}, 0u, &st) == nullptr &&
                  st == ModelLookupStatus::no_prev_frame,
              "ModelHistory world-poison seed status mismatch");
      mh.commit(1u, main_active);
      require(mh.observe_and_lookup(k, w2, {}, 1u, &st) != nullptr &&
                  st == ModelLookupStatus::matched && mh.pending_unambiguous(k),
              "ModelHistory world-poison frame 2 finite draw did not match");
      require(mh.observe_and_lookup(k, w_nan, {}, 1u, &st) == nullptr &&
                  st == ModelLookupStatus::nonfinite_pose && !mh.pending_unambiguous(k),
              "ModelHistory finite then non-finite world pose did not poison pending");
      require(mh.observe_and_lookup(k, w2, {}, 1u, &st) == nullptr &&
                  st == ModelLookupStatus::ambiguous_current && !mh.pending_unambiguous(k),
              "ModelHistory poisoned world key revived on later finite draw");
      mh.commit(2u, main_active);
      require(mh.completed_count() == 0u,
              "ModelHistory commit retained non-finite-poisoned world key");
      require(mh.observe_and_lookup(k, w3, {}, 2u, &st) == nullptr &&
                  st == ModelLookupStatus::missing_key,
              "ModelHistory next frame after non-finite world poison was not missing_key");
    }

    // 2. Finite then non-finite bone pose poisons pending and commit drops key.
    {
      ModelHistory mh;
      const auto k = make_key(102u);
      (void)mh.observe_and_lookup(k, w1, bones_ok, 0u, &st);
      mh.commit(1u, main_active);
      require(mh.observe_and_lookup(k, w2, bones_ok, 1u, &st) != nullptr &&
                  st == ModelLookupStatus::matched && mh.pending_unambiguous(k),
              "ModelHistory bone-poison frame 2 finite draw did not match");
      require(mh.observe_and_lookup(k, w2, bones_nan, 1u, &st) == nullptr &&
                  st == ModelLookupStatus::nonfinite_pose && !mh.pending_unambiguous(k),
              "ModelHistory finite then non-finite bone pose did not poison pending");
      mh.commit(2u, main_active);
      require(mh.completed_count() == 0u,
              "ModelHistory commit retained non-finite-poisoned bone key");
    }

    // 3. Non-finite-first then finite cannot revive (world and bone).
    for (bool test_bone : {false, true}) {
      ModelHistory mh;
      const auto k = make_key(test_bone ? 104u : 103u);
      const std::span<const mw34::skinning::Bone> seed_bones =
          test_bone ? std::span<const mw34::skinning::Bone>(bones_ok)
                    : std::span<const mw34::skinning::Bone>{};
      (void)mh.observe_and_lookup(k, w1, seed_bones, 0u, &st);
      mh.commit(1u, main_active);
      const auto &bad_w = test_bone ? w2 : w_nan;
      const std::span<const mw34::skinning::Bone> bad_b =
          test_bone ? std::span<const mw34::skinning::Bone>(bones_nan)
                    : std::span<const mw34::skinning::Bone>{};
      require(mh.observe_and_lookup(k, bad_w, bad_b, 1u, &st) == nullptr &&
                  st == ModelLookupStatus::nonfinite_pose && !mh.pending_unambiguous(k),
              "ModelHistory non-finite-first did not return nonfinite_pose");
      require(mh.observe_and_lookup(k, w2, seed_bones, 1u, &st) == nullptr &&
                  st == ModelLookupStatus::ambiguous_current && !mh.pending_unambiguous(k),
              "ModelHistory non-finite-first revived on subsequent finite pose");
      mh.commit(2u, main_active);
      require(mh.completed_count() == 0u,
              "ModelHistory non-finite-first committed a poisoned key");
    }

    // 4. Explicit reject_pending poisons matching earlier draw; commit drops only poisoned key.
    {
      ModelHistory mh;
      const auto k_drop = make_key(105u);
      const auto k_keep = make_key(106u);
      (void)mh.observe_and_lookup(k_drop, w1, {}, 0u, &st);
      (void)mh.observe_and_lookup(k_keep, w1, {}, 0u, &st);
      mh.commit(1u, main_active);
      require(mh.observe_and_lookup(k_drop, w2, {}, 1u, &st) != nullptr &&
                  st == ModelLookupStatus::matched && mh.pending_unambiguous(k_drop),
              "ModelHistory reject_pending frame 2 drop-key setup failed");
      require(mh.observe_and_lookup(k_keep, w2, {}, 1u, &st) != nullptr &&
                  st == ModelLookupStatus::matched && mh.pending_unambiguous(k_keep),
              "ModelHistory reject_pending frame 2 keep-key setup failed");
      mh.reject_pending(k_drop);
      require(!mh.pending_unambiguous(k_drop) && mh.pending_unambiguous(k_keep),
              "ModelHistory reject_pending did not poison only the target key");
      require(mh.observe_and_lookup(k_drop, w2, {}, 1u, &st) == nullptr &&
                  st == ModelLookupStatus::ambiguous_current,
              "ModelHistory rejected pending key did not report ambiguous_current");
      mh.commit(2u, main_active);
      require(mh.completed_count() == 1u,
              "ModelHistory commit did not drop rejected key while retaining healthy key");
      require(mh.observe_and_lookup(k_drop, w3, {}, 2u, &st) == nullptr &&
                  st == ModelLookupStatus::missing_key,
              "ModelHistory rejected key survived commit into next frame");
      require(mh.observe_and_lookup(k_keep, w3, {}, 2u, &st) != nullptr &&
                  st == ModelLookupStatus::matched,
              "ModelHistory unrelated key lost continuity after sibling reject_pending");
    }

    // 5. One-frame absence / reappearance is invalid, then recovers cleanly.
    {
      ModelHistory mh;
      const auto k = make_key(107u);
      (void)mh.observe_and_lookup(k, w1, {}, 0u, &st);
      mh.commit(1u, main_active);
      // Frame 2: view stays active, model absent.
      mh.commit(2u, main_active);
      require(mh.completed_count() == 0u, "ModelHistory retained absent key across frame 2");
      require(mh.observe_and_lookup(k, w2, {}, 2u, &st) == nullptr &&
                  st == ModelLookupStatus::missing_key,
              "ModelHistory reappeared key after 1-frame absence was not missing_key");
      mh.commit(3u, main_active);
      require(mh.observe_and_lookup(k, w3, {}, 3u, &st) != nullptr &&
                  st == ModelLookupStatus::matched,
              "ModelHistory reappeared key did not recover on following frame");
    }

    // 6. Isolated load_epoch and node_serial changes invalidate lookup.
    {
      ModelHistory mh;
      const auto k_base = make_key(108u, 1u, 1u);
      (void)mh.observe_and_lookup(k_base, w1, {}, 0u, &st);
      mh.commit(1u, main_active);
      const auto k_epoch = make_key(108u, 1u, 2u);
      const auto k_serial = make_key(108u, 2u, 1u);
      require(mh.observe_and_lookup(k_epoch, w2, {}, 1u, &st) == nullptr &&
                  st == ModelLookupStatus::missing_key,
              "ModelHistory isolated load_epoch change did not invalidate");
      require(mh.observe_and_lookup(k_serial, w2, {}, 1u, &st) == nullptr &&
                  st == ModelLookupStatus::missing_key,
              "ModelHistory isolated node_serial change did not invalidate");
    }

    // 7. bone_count_mismatch (1 -> 2 bones and 1 -> 0 bones).
    {
      ModelHistory mh;
      const auto k = make_key(109u);
      (void)mh.observe_and_lookup(k, w1, bones_ok, 0u, &st);
      mh.commit(1u, main_active);
      require(mh.observe_and_lookup(k, w2, bones_two, 1u, &st) == nullptr &&
                  st == ModelLookupStatus::bone_count_mismatch,
              "ModelHistory 1->2 bone count change did not report bone_count_mismatch");

      ModelHistory mh2;
      (void)mh2.observe_and_lookup(k, w1, bones_ok, 0u, &st);
      mh2.commit(1u, main_active);
      require(mh2.observe_and_lookup(k, w2, {}, 1u, &st) == nullptr &&
                  st == ModelLookupStatus::bone_count_mismatch,
              "ModelHistory 1->0 bone count change did not report bone_count_mismatch");
    }
    std::fprintf(stderr, "camera-history: ModelHistory poison/absence/key/bone regressions passed\n");
  }
}

void check_drawn_camera_bridge(SDL_Window* window, sdlfe::RendererBackend backend) {
  using namespace mw34::temporal;
  const auto* old_value = std::getenv("MW34_TEMPORAL_INPUTS");
  const auto saved = old_value ? std::optional<std::string>(old_value) : std::nullopt;
  struct Restore {
    std::optional<std::string> value;
    ~Restore() { local_light_test_env("MW34_TEMPORAL_INPUTS", value ? value->c_str() : nullptr); }
  } restore{saved};
  local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
#ifdef MW3_PACKAGE_BUILD
  require(!cc_mw3_re::configure_bridge(backend).temporal_inputs, "camera-package enabled diagnostics");
  // Only a player's FSR turns camera history on in a package; the development switch must not.
  const auto renderer = make_check_renderer(window, backend);
  require(!zcls::interp::camera_history_enabled(), "camera-package enabled interp history");
  return;
#else
  require(cc_mw3_re::configure_bridge(backend).temporal_inputs, "camera-dev control is forced off");
  require(!zcls::interp::camera_history_enabled(),
          "camera-bridge interp history was enabled before renderer creation");
  const auto benchmark_output = std::filesystem::temp_directory_path() /
      ("mw3-camera-history-" + std::to_string(SDL_GetTicksNS()));
  sdlfe::benchmark::Run benchmark({}, 0, 32, 32, benchmark_output, {});
  sdlfe::CoreCriticalAssets scored;
  scored.benchmark_run = &benchmark;
  require(!cc_mw3_re::configure_bridge(backend, {}, scored).temporal_inputs,
          "camera-benchmark enabled diagnostics");
  auto renderer = make_check_renderer(window, backend);
  require(zcls::interp::camera_history_enabled(),
          "camera-bridge did not enable interp history for active temporal renderer");
  renderer->set_viewport(0, 0, 32, 32);
  for (unsigned number = 1; number <= 3; ++number) {
    renderer->begin_drawn_frame(42, (3U << 16) | 1U);
    renderer->capture_drawn_camera(camera_history_fixture(0, number * .25f));
    renderer->capture_drawn_camera(camera_history_fixture(1, 10 + number));
    renderer->begin_gameplay_world();
    renderer->clear(true, 0, 0, 0);
    quad(*renderer, 4, 28, .5f, 0xffe08040);
    renderer->end_scene();
    renderer->begin_scene();
    quad(*renderer, 8, 24, .6f, 0xff4080e0);
    renderer->end_scene();
    require(renderer->camera_history_state().completed_frame() == number - 1,
            "camera-bridge advanced at EndScene");
    {
      struct FloatEnvironment {
        std::fenv_t saved;
        FloatEnvironment() { require(std::fegetenv(&saved) == 0, "camera-FP save failed"); }
        ~FloatEnvironment() { std::fesetenv(&saved); }
      } preserve;
      require(std::fesetround(FE_DOWNWARD) == 0, "camera-FP rounding setup failed");
      std::feclearexcept(FE_ALL_EXCEPT);
      std::feraiseexcept(FE_DIVBYZERO);
      const int flags = std::fetestexcept(FE_ALL_EXCEPT);
      renderer->end_drawn_frame();
      require(std::fegetround() == FE_DOWNWARD && std::fetestexcept(FE_ALL_EXCEPT) == flags,
              "camera-FP completion changed the guest environment");
    }
    const auto state = renderer->camera_history_state();
    require(state.completed_frame() == number && state.pairs().size() == 2,
            "camera-bridge did not complete both views once");
    for (const auto& [view, pair] : state.pairs()) {
      require(pair.current && pair.current->mode == ((3U << 16) | 1U),
              "camera-bridge lost current or packed mode");
      if (number == 1)
        require(!pair.valid() && pair.reset == Reset::transition &&
                    state.last_reset() == Reset::transition,
                "camera-bridge first target frame did not seed transition history");
      else
        require(pair.valid() && pair.previous->frame == number - 1,
                "camera-bridge lost the previous drawn frame");
    }
  }
  const std::pair<const char*, std::function<void()>> transitions[] = {
      {"menu/cinematic canvas", [&] { renderer->set_frontend_canvas(true); }},
      {"Mech Lab", [&] { renderer->set_lab_preview_lighting(true); }},
      {"mission/load", [&] { renderer->reset_scene_resources(); }},
      {"pause/resume", [&] { renderer->reset_drawn_camera_history(); }},
      {"non-mission present", [&] { renderer->present(); renderer->present(); }}};
  for (const auto& [name, enter] : transitions) {
    enter();
    require(renderer->camera_history_state().pairs().empty(), name);
    const auto before_transition = renderer->camera_history_state().completed_frame();
    if (std::string_view(name) == "menu/cinematic canvas" || std::string_view(name) == "Mech Lab") {
      renderer->begin_drawn_frame(42, 1);
      require(!renderer->wants_drawn_camera(),
              "camera-nonmission context admitted a mission camera");
      renderer->end_drawn_frame(false);
      require(renderer->camera_history_state().completed_frame() == before_transition,
              "camera-nonmission draw advanced history");
    }
    renderer->set_frontend_canvas(false);
    renderer->set_lab_preview_lighting(false);
    for (unsigned recovery = 1; recovery <= 2; ++recovery) {
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(camera_history_fixture());
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      quad(*renderer, 4, 28, .5f, 0xffe08040);
      renderer->end_scene();
      renderer->end_drawn_frame();
      const auto state = renderer->camera_history_state();
      require(state.completed_frame() == before_transition + recovery && state.pairs().size() == 1,
              "camera-transition did not record its first current camera");
      const auto& pair = state.pairs().begin()->second;
      require(pair.current && (recovery == 1
                  ? (!pair.valid() && pair.reset == Reset::transition &&
                     state.last_reset() == Reset::transition)
                  : (pair.valid() && pair.previous->frame == before_transition + 1)),
              "camera-transition did not recover on the second frame");
    }
    const auto recovered = renderer->camera_history_state();
    require(!recovered.pairs().empty() && recovered.pairs().begin()->second.valid(),
            "camera-transition never recovered with real camera samples");
  }
  {
    const auto before_abort = renderer->camera_history_state().completed_frame();
    renderer->begin_drawn_frame(42, 1);
    renderer->capture_drawn_camera(camera_history_fixture());
    renderer->begin_gameplay_world();
    renderer->clear(true, 0, 0, 0);
    quad(*renderer, 4, 28, .5f, 0xffe08040);
    renderer->end_scene();
    renderer->end_drawn_frame(false);
    require(renderer->camera_history_state().completed_frame() == before_abort &&
                renderer->camera_history_state().pairs().empty(),
            "camera-aborted hardware frame advanced history");
    renderer->present();
    for (unsigned recovery = 1; recovery <= 2; ++recovery) {
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(camera_history_fixture());
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      quad(*renderer, 4, 28, .5f, 0xffe08040);
      renderer->end_scene();
      renderer->end_drawn_frame();
      const auto state = renderer->camera_history_state();
      require(state.completed_frame() == before_abort + recovery && state.pairs().size() == 1,
              "camera-aborted recovery lost sequence or current");
      const auto& pair = state.pairs().begin()->second;
      require(recovery == 1 ? pair.current && pair.reset == Reset::transition : pair.valid(),
              "camera-aborted recovery retained stale history");
    }
  }
  {
    sdlfe::CoreCriticalQuality quality;
    quality.antialiasing = "ssaa4";
    auto supersampled = make_check_renderer(window, backend, quality);
    supersampled->set_viewport(0, 0, 32, 32);
    for (unsigned number = 1; number <= 2; ++number) {
      supersampled->begin_drawn_frame(42, 1);
      supersampled->capture_drawn_camera(camera_history_fixture());
      supersampled->begin_gameplay_world();
      supersampled->clear(true, 0, 0, 0);
      quad(*supersampled, 4, 28, .5f, 0xffe08040);
      supersampled->end_scene();
      supersampled->end_drawn_frame();
      const auto state = supersampled->camera_history_state();
      require(state.pairs().size() == 1 && state.pairs().begin()->second.current &&
                  state.pairs().begin()->second.current->sizes ==
                      std::array<unsigned, 6>{32, 32, 32, 32, 64, 64},
              "camera-sizes first SSAA frame lost the current raster size");
      require(number == 1 ? state.last_reset() == Reset::transition
                          : state.pairs().begin()->second.valid(),
              "camera-sizes SSAA recovery was delayed");
    }
    const auto state = supersampled->camera_history_state();
    require(!state.pairs().empty() && state.pairs().begin()->second.current->sizes ==
                std::array<unsigned, 6>{32, 32, 32, 32, 64, 64},
            "camera-sizes confused the SSAA raster with output pixels");
  }
  {
    cc_mw3_re::RendererBridgeConfig config;
    config.temporal_inputs = true;
    config.world_scale_percent = 75;
    mw34::vkscene::Renderer reduced(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                    {}, {1, 1, 1, false}, false, {}, false, config);
    mw34::vkscene::Scene scene{};
    scene.width = scene.height = 32;
    scene.has_depth = true;
    mw34::vkscene::Clear clear{};
    clear.flags = 3;
    clear.color[3] = 1.f;
    clear.z = 1.f;
    clear.rects.push_back({{0, 0}, {32, 32}});
    scene.clears.push_back(clear);
    scene.order.push_back({true, 0});
    DrawnFrame frame;
    for (unsigned number = 1; number <= 2; ++number) {
      frame.begin(42, 1);
      frame.observe(camera_history_fixture());
      reduced.begin_gameplay_world(frame.active());
      reduced.render(scene, false, false);
      require(reduced.reduced_world_active_for_test(), "camera-reduced target was not active");
      if (number == 2) reduced.end_gameplay_world();
      reduced.complete_drawn_camera_frame(frame.finish());
      require(reduced.camera_history.pairs().size() == 1,
              "camera-reduced completion lost its first current camera");
      const auto& pair = reduced.camera_history.pairs().begin()->second;
      require(pair.current && pair.current->sizes ==
                  std::array<unsigned, 6>{32, 32, 32, 32, 24, 24},
              "camera-reduced active target reported output as internal dimensions");
      if (number == 1) reduced.end_gameplay_world();
      else require(pair.valid(), "camera-reduced active phase changed output attachment identity");
      reduced.reset_gameplay_world();
    }
    reduced.settle();
  }
  // B1: missing resident frame must advance neither producer nor History clock.
  {
    auto missing_resident = make_check_renderer(window, backend);
    missing_resident->set_viewport(0, 0, 32, 32);
    missing_resident->begin_drawn_frame(42, 1);
    missing_resident->capture_drawn_camera(camera_history_fixture());
    missing_resident->end_drawn_frame(true);
    require(missing_resident->camera_history_state().completed_frame() == 0 &&
                missing_resident->camera_history_state().pairs().empty(),
            "camera-missing-resident advanced history without a resident frame");
    for (unsigned recovery = 1; recovery <= 2; ++recovery) {
      missing_resident->begin_drawn_frame(42, 1);
      missing_resident->capture_drawn_camera(camera_history_fixture(0, recovery * 0.25f));
      missing_resident->begin_gameplay_world();
      missing_resident->clear(true, 0, 0, 0);
      quad(*missing_resident, 4, 28, .5f, 0xffe08040);
      missing_resident->end_scene();
      missing_resident->end_drawn_frame(true);
      const auto state = missing_resident->camera_history_state();
      require(state.completed_frame() == recovery && state.pairs().size() == 1,
              "camera-missing-resident recovery lost clock alignment");
      const auto& pair = state.pairs().begin()->second;
      require(pair.current &&
                  (recovery == 1
                       ? (!pair.valid() && pair.reset == Reset::transition &&
                          state.last_reset() == Reset::transition)
                       : (pair.valid() && pair.previous->frame == 1)),
              "camera-missing-resident did not recover on the second valid frame");
    }
    std::fprintf(stderr, "camera-bridge-gating: missing-resident (%s) passed\n",
                 threaded_checks ? "render-thread" : "inline");
  }
  // B2: target failure leaving stale backend handles (mid-draw and start gating).
  {
    auto target_fail = make_check_renderer(window, backend);
    target_fail->set_viewport(0, 0, 32, 32);
    require(target_fail->prepare_mission_scene({0, 1}, true, 32, 32) ==
                platform::MissionAdmission::kReady,
            "camera-target fixture could not admit initial mission targets");
    target_fail->begin_drawn_frame(42, 1);
    target_fail->capture_drawn_camera(camera_history_fixture(0, 0.25f));
    target_fail->begin_gameplay_world();
    target_fail->clear(true, 0, 0, 0);
    quad(*target_fail, 4, 28, .5f, 0xffe08040);
    target_fail->end_scene();
    target_fail->end_drawn_frame(true);
    const auto before_target_fail = target_fail->camera_history_state().completed_frame();
    const auto before_targets = cc_mw3_re::testing::mission_target_test_state(*target_fail);
    require(before_target_fail == 1 && before_targets.has_usable_targets,
            "camera-target fixture did not establish usable initial targets");
    const uint32_t next_w = before_targets.raster_width == 64 ? 48u : 64u;
    const uint32_t next_h = before_targets.raster_height == 64 ? 48u : 64u;
    target_fail->mission_scene_changed({0, 1}, true);
    mw34::vkscene::PreloadFaultInjection target_oom{};
    target_oom.fail_target_kind = mw34::vkscene::TargetFaultKind::resize;
    target_oom.fail_next_target_allocations = 4;
    target_oom.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    cc_mw3_re::testing::set_preload_fault_injection(*target_fail, target_oom);
    target_fail->begin_drawn_frame(42, 1);
    require(target_fail->wants_drawn_camera(),
            "camera-target mid-draw fixture did not start active");
    target_fail->capture_drawn_camera(camera_history_fixture(0, 0.5f));
    require(target_fail->prepare_mission_scene_for_drawable(
                {0, 1}, true, next_w, next_h, next_w, next_h) ==
                platform::MissionAdmission::kOutOfVideoMemory,
            "camera-target OOM did not fail mission target admission");
    require(target_fail->mission_targets_unusable(),
            "camera-target OOM did not mark mission targets unusable");
    require(cc_mw3_re::testing::mission_target_test_state(*target_fail).has_usable_targets,
            "camera-target OOM fixture did not retain stale backend handles");
    require(!target_fail->wants_drawn_camera(),
            "camera-target unusable still wanted camera during active draw");
    target_fail->end_drawn_frame(true);
    require(target_fail->camera_history_state().completed_frame() == before_target_fail &&
                target_fail->camera_history_state().pairs().empty(),
            "camera-target mid-draw failure advanced history or kept pairs");
    target_fail->begin_drawn_frame(42, 1);
    require(!target_fail->wants_drawn_camera(),
            "camera-target unusable admitted a camera at frame start");
    target_fail->capture_drawn_camera(camera_history_fixture(0, 0.75f));
    target_fail->end_drawn_frame(true);
    require(target_fail->camera_history_state().completed_frame() == before_target_fail &&
                target_fail->camera_history_state().pairs().empty(),
            "camera-target start-gated failure advanced history or kept pairs");
    cc_mw3_re::testing::set_preload_fault_injection(*target_fail, {});
    require(target_fail->prepare_mission_scene({0, 1}, true, 32, 32) ==
                platform::MissionAdmission::kReady,
            "camera-target fixture could not recover mission targets");
    for (unsigned recovery = 1; recovery <= 2; ++recovery) {
      target_fail->begin_drawn_frame(42, 1);
      target_fail->capture_drawn_camera(camera_history_fixture(0, 1.0f + recovery * 0.25f));
      target_fail->begin_gameplay_world();
      target_fail->clear(true, 0, 0, 0);
      quad(*target_fail, 4, 28, .5f, 0xffe08040);
      target_fail->end_scene();
      target_fail->end_drawn_frame(true);
      const auto state = target_fail->camera_history_state();
      require(state.completed_frame() == before_target_fail + recovery && state.pairs().size() == 1,
              "camera-target recovery lost clock alignment");
      const auto& pair = state.pairs().begin()->second;
      require(pair.current &&
                  (recovery == 1
                       ? (!pair.valid() && pair.reset == Reset::transition &&
                          state.last_reset() == Reset::transition)
                       : (pair.valid() && pair.previous->frame == before_target_fail + 1)),
              "camera-target did not recover on the second valid frame");
    }
    std::fprintf(stderr, "camera-bridge-gating: target-unusable-stale-handles (%s) passed\n",
                 threaded_checks ? "render-thread" : "inline");
    // B2b: independently verify mission_targets_unusable_ inside
    // can_complete_drawn_frame without masking by zero resident dimensions or
    // empty prior pairs.
    {
      auto unusable_guard = make_check_renderer(window, backend);
      unusable_guard->set_viewport(0, 0, 32, 32);
      unusable_guard->begin_drawn_frame(42, 1);
      unusable_guard->capture_drawn_camera(camera_history_fixture(0, 0.25f));
      unusable_guard->begin_gameplay_world();
      unusable_guard->clear(true, 0, 0, 0);
      quad(*unusable_guard, 4, 28, .5f, 0xffe08040);
      unusable_guard->end_scene();
      unusable_guard->end_drawn_frame(true);
      const auto before_unusable = unusable_guard->camera_history_state().completed_frame();
      require(before_unusable == 1 && unusable_guard->camera_history_state().pairs().size() == 1 &&
                  cc_mw3_re::testing::mission_target_test_state(*unusable_guard).has_usable_targets,
              "camera-unusable-guard fixture did not establish usable targets and live pair");

      unusable_guard->begin_drawn_frame(42, 1);
      unusable_guard->capture_drawn_camera(camera_history_fixture(0, 0.5f));
      unusable_guard->begin_gameplay_world();
      unusable_guard->clear(true, 0, 0, 0);
      quad(*unusable_guard, 4, 28, .5f, 0xffe08040);
      unusable_guard->end_scene();
      cc_mw3_re::testing::set_mission_targets_unusable_for_test(*unusable_guard, true);
      require(!unusable_guard->wants_drawn_camera(),
              "camera-unusable-guard still wanted camera with unusable flag set");
      require(!unusable_guard->camera_history_state().pairs().empty() &&
                  cc_mw3_re::testing::mission_target_test_state(*unusable_guard).has_usable_targets,
              "camera-unusable-guard seam did not preserve live pairs and usable backend targets");
      unusable_guard->end_drawn_frame(true);
      require(unusable_guard->camera_history_state().completed_frame() == before_unusable &&
                  unusable_guard->camera_history_state().pairs().empty(),
              "camera-unusable-guard allowed completion while mission_targets_unusable_ was set");

      cc_mw3_re::testing::set_mission_targets_unusable_for_test(*unusable_guard, false);
      for (unsigned recovery = 1; recovery <= 2; ++recovery) {
        unusable_guard->begin_drawn_frame(42, 1);
        unusable_guard->capture_drawn_camera(camera_history_fixture(0, 0.75f + recovery * 0.25f));
        unusable_guard->begin_gameplay_world();
        unusable_guard->clear(true, 0, 0, 0);
        quad(*unusable_guard, 4, 28, .5f, 0xffe08040);
        unusable_guard->end_scene();
        unusable_guard->end_drawn_frame(true);
        const auto state = unusable_guard->camera_history_state();
        require(state.completed_frame() == before_unusable + recovery && state.pairs().size() == 1,
                "camera-unusable-guard recovery lost clock alignment");
        const auto& pair = state.pairs().begin()->second;
        require(pair.current &&
                    (recovery == 1
                         ? (!pair.valid() && pair.reset == Reset::transition &&
                            state.last_reset() == Reset::transition)
                         : (pair.valid() && pair.previous->frame == before_unusable + 1)),
                "camera-unusable-guard did not recover on the second valid frame");
      }
      std::fprintf(stderr, "camera-bridge-gating: target-unusable-direct-predicate (%s) passed\n",
                   threaded_checks ? "render-thread" : "inline");
    }
  }
  // B3: producer failure (mid-draw and start gating) and recovery after reset.
  {
    auto failed_producer = make_check_renderer(window, backend);
    failed_producer->set_viewport(0, 0, 32, 32);
    failed_producer->begin_drawn_frame(42, 1);
    failed_producer->capture_drawn_camera(camera_history_fixture(0, 0.25f));
    failed_producer->begin_gameplay_world();
    failed_producer->clear(true, 0, 0, 0);
    quad(*failed_producer, 4, 28, .5f, 0xffe08040);
    failed_producer->end_scene();
    failed_producer->end_drawn_frame(true);
    const auto before_abandon = failed_producer->camera_history_state().completed_frame();
    require(before_abandon == 1, "camera-producer-failed fixture did not seed frame 1");
    failed_producer->begin_drawn_frame(42, 1);
    failed_producer->capture_drawn_camera(camera_history_fixture(0, 0.5f));
    failed_producer->begin_gameplay_world();
    failed_producer->clear(true, 0, 0, 0);
    quad(*failed_producer, 4, 28, .5f, 0xffe08040);
    failed_producer->end_scene();
    failed_producer->abandon_producer_work();
    require(!failed_producer->wants_drawn_camera(),
            "camera-producer-failed still wanted camera after mid-draw abandonment");
    failed_producer->end_drawn_frame(true);
    require(failed_producer->camera_history_state().completed_frame() == before_abandon &&
                failed_producer->camera_history_state().pairs().empty(),
            "camera-producer-failed mid-draw abandonment advanced history or kept pairs");
    failed_producer->begin_drawn_frame(42, 1);
    require(!failed_producer->wants_drawn_camera(),
            "camera-producer-failed admitted camera at frame start");
    failed_producer->capture_drawn_camera(camera_history_fixture(0, 0.75f));
    failed_producer->end_drawn_frame(true);
    require(failed_producer->camera_history_state().completed_frame() == before_abandon &&
                failed_producer->camera_history_state().pairs().empty(),
            "camera-producer-failed start-gated frame advanced history or kept pairs");
    failed_producer->reset_producer_work();
    for (unsigned recovery = 1; recovery <= 2; ++recovery) {
      failed_producer->begin_drawn_frame(42, 1);
      failed_producer->capture_drawn_camera(camera_history_fixture(0, 1.0f + recovery * 0.25f));
      failed_producer->begin_gameplay_world();
      failed_producer->clear(true, 0, 0, 0);
      quad(*failed_producer, 4, 28, .5f, 0xffe08040);
      failed_producer->end_scene();
      failed_producer->end_drawn_frame(true);
      const auto state = failed_producer->camera_history_state();
      require(state.completed_frame() == before_abandon + recovery && state.pairs().size() == 1,
              "camera-producer-failed recovery lost clock alignment");
      const auto& pair = state.pairs().begin()->second;
      require(pair.current &&
                  (recovery == 1
                       ? (!pair.valid() && pair.reset == Reset::transition &&
                          state.last_reset() == Reset::transition)
                       : (pair.valid() && pair.previous->frame == before_abandon + 1)),
              "camera-producer-failed did not recover on the second valid frame");
    }
    std::fprintf(stderr, "camera-bridge-gating: producer-failed (%s) passed\n",
                 threaded_checks ? "render-thread" : "inline");
  }
  // B4: frontend canvas and Mech Lab entered during an active draw (end_drawn_frame(true)).
  {
    const std::pair<const char*, std::function<void(cc_mw3_re::VulkanFrameRenderer&, bool)>>
        non_mission_modes[] = {
            {"frontend-canvas-during-draw",
             [](auto& target, bool on) { target.set_frontend_canvas(on); }},
            {"lab-preview-during-draw",
             [](auto& target, bool on) { target.set_lab_preview_lighting(on); }}};
    for (const auto& [label, set_mode] : non_mission_modes) {
      const auto before_mode = renderer->camera_history_state().completed_frame();
      renderer->begin_drawn_frame(42, 1);
      require(renderer->wants_drawn_camera(), "camera-nonmission active draw did not start open");
      renderer->capture_drawn_camera(camera_history_fixture(0, 0.25f));
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      quad(*renderer, 4, 28, .5f, 0xffe08040);
      renderer->end_scene();
      set_mode(*renderer, true);
      require(!renderer->wants_drawn_camera(),
              "camera-nonmission mode entered mid-draw still wanted camera");
      renderer->end_drawn_frame(true);
      require(renderer->camera_history_state().completed_frame() == before_mode &&
                  renderer->camera_history_state().pairs().empty(),
              "camera-nonmission mode entered mid-draw advanced history or kept pairs");
      // Start-gated frame with end_drawn_frame(true) while still in non-mission mode.
      renderer->begin_drawn_frame(42, 1);
      require(!renderer->wants_drawn_camera(),
              "camera-nonmission mode admitted camera at frame start");
      renderer->capture_drawn_camera(camera_history_fixture(0, 0.5f));
      renderer->end_drawn_frame(true);
      require(renderer->camera_history_state().completed_frame() == before_mode &&
                  renderer->camera_history_state().pairs().empty(),
              "camera-nonmission start-gated end_drawn_frame(true) advanced history");
      set_mode(*renderer, false);
      for (unsigned recovery = 1; recovery <= 2; ++recovery) {
        renderer->begin_drawn_frame(42, 1);
        renderer->capture_drawn_camera(camera_history_fixture(0, 0.75f + recovery * 0.25f));
        renderer->begin_gameplay_world();
        renderer->clear(true, 0, 0, 0);
        quad(*renderer, 4, 28, .5f, 0xffe08040);
        renderer->end_scene();
        renderer->end_drawn_frame(true);
        const auto state = renderer->camera_history_state();
        require(state.completed_frame() == before_mode + recovery && state.pairs().size() == 1,
                "camera-nonmission mid-draw recovery lost clock alignment");
        const auto& pair = state.pairs().begin()->second;
        require(pair.current &&
                    (recovery == 1
                         ? (!pair.valid() && pair.reset == Reset::transition &&
                            state.last_reset() == Reset::transition)
                         : (pair.valid() && pair.previous->frame == before_mode + 1)),
                "camera-nonmission mid-draw did not recover on the second valid frame");
      }
      std::fprintf(stderr, "camera-bridge-gating: %s (%s) passed\n", label,
                   threaded_checks ? "render-thread" : "inline");
    }
  }
  // B5: resident_frontend_ completion guard. Drawing an actual frontend canvas,
  // turning frontend scope off, and running a draw-less capture/end must not
  // advance the clock until an actual mission draw ensures a mission extent.
  {
    auto frontend_resident = make_check_renderer(window, backend);
    frontend_resident->set_viewport(0, 0, 32, 32);
    frontend_resident->set_frontend_canvas(true);
    frontend_resident->begin_gameplay_world();
    frontend_resident->clear(true, 0, 0, 0);
    quad(*frontend_resident, 4, 28, .5f, 0xffe08040);
    frontend_resident->end_scene();
    const auto canvas_state = cc_mw3_re::testing::mission_target_test_state(*frontend_resident);
    require(canvas_state.frontend_canvas && canvas_state.has_usable_targets,
            "camera-resident-frontend fixture did not establish a resident frontend canvas");
    frontend_resident->set_frontend_canvas(false);
    frontend_resident->begin_drawn_frame(42, 1);
    frontend_resident->capture_drawn_camera(camera_history_fixture(0, 0.25f));
    frontend_resident->end_drawn_frame(true);
    require(frontend_resident->camera_history_state().completed_frame() == 0 &&
                frontend_resident->camera_history_state().pairs().empty(),
            "camera-resident-frontend draw-less end advanced history against frontend target");
    for (unsigned recovery = 1; recovery <= 2; ++recovery) {
      frontend_resident->begin_drawn_frame(42, 1);
      frontend_resident->capture_drawn_camera(camera_history_fixture(0, 0.5f + recovery * 0.25f));
      frontend_resident->begin_gameplay_world();
      frontend_resident->clear(true, 0, 0, 0);
      quad(*frontend_resident, 4, 28, .5f, 0xffe08040);
      frontend_resident->end_scene();
      frontend_resident->end_drawn_frame(true);
      const auto state = frontend_resident->camera_history_state();
      require(state.completed_frame() == recovery && state.pairs().size() == 1,
              "camera-resident-frontend recovery lost clock alignment");
      const auto& pair = state.pairs().begin()->second;
      require(!cc_mw3_re::testing::mission_target_test_state(*frontend_resident).frontend_canvas,
              "camera-resident-frontend mission draw kept frontend canvas resident");
      require(pair.current &&
                  (recovery == 1
                       ? (!pair.valid() && pair.reset == Reset::transition &&
                          state.last_reset() == Reset::transition)
                       : (pair.valid() && pair.previous->frame == 1)),
              "camera-resident-frontend did not recover on the second valid mission frame");
    }
    std::fprintf(stderr, "camera-bridge-gating: resident-frontend (%s) passed\n",
                 threaded_checks ? "render-thread" : "inline");
  }
  // Null-renderer guard in reset_drawn_camera_history: must not dereference a
  // null backend while still invalidating the producer's drawn_camera_frame_.
  {
    auto null_reset = make_check_renderer(window, backend);
    null_reset->set_viewport(0, 0, 32, 32);
    for (unsigned number = 1; number <= 2; ++number) {
      null_reset->begin_drawn_frame(42, 1);
      null_reset->capture_drawn_camera(camera_history_fixture(0, number * 0.25f));
      null_reset->begin_gameplay_world();
      null_reset->clear(true, 0, 0, 0);
      quad(*null_reset, 4, 28, .5f, 0xffe08040);
      null_reset->end_scene();
      null_reset->end_drawn_frame(true);
    }
    require(null_reset->camera_history_state().completed_frame() == 2 &&
                null_reset->camera_history_state().pairs().size() == 1 &&
                null_reset->camera_history_state().pairs().begin()->second.valid(),
            "camera-null-reset fixture did not establish a valid pair");
    cc_mw3_re::testing::reset_drawn_camera_history_with_null_backend_for_test(*null_reset);
    null_reset->begin_drawn_frame(42, 1);
    null_reset->capture_drawn_camera(camera_history_fixture(0, 0.75f));
    null_reset->begin_gameplay_world();
    null_reset->clear(true, 0, 0, 0);
    quad(*null_reset, 4, 28, .5f, 0xffe08040);
    null_reset->end_scene();
    null_reset->end_drawn_frame(true);
    const auto after_reset = null_reset->camera_history_state();
    require(after_reset.completed_frame() == 3 && after_reset.pairs().size() == 1 &&
                after_reset.pairs().begin()->second.current &&
                !after_reset.pairs().begin()->second.valid() &&
                after_reset.pairs().begin()->second.reset == Reset::transition &&
                after_reset.last_reset() == Reset::transition,
            "camera-null-reset did not preserve producer invalidation");
    null_reset->begin_drawn_frame(42, 1);
    null_reset->capture_drawn_camera(camera_history_fixture(0, 1.0f));
    null_reset->begin_gameplay_world();
    null_reset->clear(true, 0, 0, 0);
    quad(*null_reset, 4, 28, .5f, 0xffe08040);
    null_reset->end_scene();
    null_reset->end_drawn_frame(true);
    require(null_reset->camera_history_state().completed_frame() == 4 &&
                null_reset->camera_history_state().pairs().begin()->second.valid(),
            "camera-null-reset did not recover pairing on the following frame");
    std::fprintf(stderr, "camera-bridge-gating: null-renderer-reset (%s) passed\n",
                 threaded_checks ? "render-thread" : "inline");
  }
  // C: exception before submission (flush) and before History::complete, both
  // inline and on the render thread, leaving an abortable scope and aligned clocks.
  {
    struct FaultObserver : cc_mw3_re::testing::ProducerViewObserver {
      cc_mw3_re::testing::ProducerViewStage fail_stage{};
      bool armed{};
      unsigned hits{};
      void producer(const cc_mw3_re::testing::ProducerViewObservation& obs) override {
        if (armed && obs.stage == fail_stage) {
          armed = false;
          ++hits;
          throw std::runtime_error("authored camera-history completion fault");
        }
      }
      void backend(const cc_mw3_re::testing::ProducerViewObservation&) noexcept override {}
    };
    const std::pair<const char*, cc_mw3_re::testing::ProducerViewStage> fault_cases[] = {
        {"before-submission", cc_mw3_re::testing::ProducerViewStage::packet},
        {"before-history-complete",
         cc_mw3_re::testing::ProducerViewStage::camera_history_complete}};
    for (const auto& [label, stage] : fault_cases) {
      auto fault_renderer = make_check_renderer(window, backend);
      fault_renderer->set_viewport(0, 0, 32, 32);
      auto draw_valid_frame = [&](float x) {
        fault_renderer->begin_drawn_frame(42, 1);
        fault_renderer->capture_drawn_camera(camera_history_fixture(0, x));
        fault_renderer->begin_gameplay_world();
        fault_renderer->clear(true, 0, 0, 0);
        quad(*fault_renderer, 4, 28, .5f, 0xffe08040);
        fault_renderer->end_scene();
        fault_renderer->end_drawn_frame();
      };
      draw_valid_frame(0.25f);
      const auto before_fault = fault_renderer->camera_history_state().completed_frame();
      require(before_fault == 1 && fault_renderer->camera_history_state().pairs().size() == 1,
              "camera-fault fixture did not seed initial frame");

      FaultObserver observer;
      observer.fail_stage = stage;
      observer.armed = true;
      require(cc_mw3_re::testing::observe_producer_views(*fault_renderer, &observer),
              "camera-fault could not install producer observer");
      struct UninstallObserver {
        cc_mw3_re::VulkanFrameRenderer* target;
        ~UninstallObserver() {
          if (target) (void)cc_mw3_re::testing::observe_producer_views(*target, nullptr);
        }
      } uninstall{fault_renderer.get()};

      fault_renderer->begin_drawn_frame(42, 1);
      fault_renderer->capture_drawn_camera(camera_history_fixture(0, 0.5f));
      fault_renderer->begin_gameplay_world();
      fault_renderer->clear(true, 0, 0, 0);
      quad(*fault_renderer, 4, 28, .5f, 0xffe08040);
      // For before-submission, leave the scene unflushed so end_drawn_frame's
      // flush() hits ProducerViewStage::packet before submitting completion.
      if (stage == cc_mw3_re::testing::ProducerViewStage::camera_history_complete)
        fault_renderer->end_scene();
      const auto end_frame_throws = [&] {
        try {
          fault_renderer->end_drawn_frame(true);
        } catch (const std::runtime_error&) {
          return true;
        }
        return false;
      };
      bool threw = end_frame_throws();
      // The render thread completes the frame after end_drawn_frame() has returned. The failed
      // frame still counts, but keeps no pair, and the next end_drawn_frame() reports it.
      const bool reported_next_frame =
          threaded_checks &&
          stage == cc_mw3_re::testing::ProducerViewStage::camera_history_complete;
      if (reported_next_frame) {
        const auto failed = fault_renderer->camera_history_state();
        require(!threw && failed.completed_frame() == before_fault + 1 && failed.pairs().empty(),
                "camera-fault on the render thread kept a pair or lost the frame count");
        fault_renderer->begin_drawn_frame(42, 1);
        threw = end_frame_throws();
      }
      require(threw && observer.hits == 1,
              "camera-fault did not throw at the injected completion boundary");
      const auto clock_after_fault = before_fault + (reported_next_frame ? 1 : 0);
      require(fault_renderer->camera_history_state().completed_frame() == clock_after_fault &&
                  (reported_next_frame || !fault_renderer->camera_history_state().pairs().empty()),
              "camera-fault advanced History clock or dropped prior pairs before present");
      // Call present() BEFORE abort(false): end_drawn_frame must have cleared
      // temporal_frame_since_present_ at entry so present() resets stale pairs
      // without advancing the clock.
      fault_renderer->present();
      require(fault_renderer->camera_history_state().completed_frame() == clock_after_fault &&
                  fault_renderer->camera_history_state().pairs().empty(),
              "camera-fault present before abort did not clear prior pairs or changed clock");
      // Destructor-equivalent abort(false) must succeed without double-finish
      // and keep producer and consumer clocks aligned.
      fault_renderer->end_drawn_frame(false);
      require(fault_renderer->camera_history_state().completed_frame() == clock_after_fault &&
                  fault_renderer->camera_history_state().pairs().empty(),
              "camera-fault abort(false) advanced History or retained pairs");
      uninstall.target = nullptr;
      require(cc_mw3_re::testing::observe_producer_views(*fault_renderer, nullptr),
              "camera-fault could not uninstall producer observer");

      for (unsigned recovery = 1; recovery <= 2; ++recovery) {
        draw_valid_frame(0.75f + recovery * 0.25f);
        const auto state = fault_renderer->camera_history_state();
        require(state.completed_frame() == clock_after_fault + recovery &&
                    state.pairs().size() == 1,
                "camera-fault recovery lost clock alignment");
        const auto& pair = state.pairs().begin()->second;
        require(pair.current &&
                    (recovery == 1
                         ? (!pair.valid() && pair.reset == Reset::transition &&
                            state.last_reset() == Reset::transition)
                         : (pair.valid() && pair.previous->frame == clock_after_fault + 1)),
                "camera-fault did not recover pairing on the second valid frame");
      }
      std::fprintf(stderr, "camera-bridge-fault: %s (%s) passed\n", label,
                   threaded_checks ? "render-thread" : "inline");
    }
  }
  // D: ending a frame must not wait for the render thread. The observer holds the completion on the
  // render thread until end_drawn_frame() has returned on this one.
  if (threaded_checks) {
    struct HoldCompletion : cc_mw3_re::testing::ProducerViewObserver {
      std::promise<void> frame_ended;
      std::atomic<bool> ended_first{};
      void producer(const cc_mw3_re::testing::ProducerViewObservation& observation) override {
        if (observation.stage == cc_mw3_re::testing::ProducerViewStage::camera_history_complete)
          ended_first = frame_ended.get_future().wait_for(std::chrono::seconds(10)) ==
                        std::future_status::ready;
      }
      void backend(const cc_mw3_re::testing::ProducerViewObservation&) noexcept override {}
    } hold;
    auto unblocked = make_check_renderer(window, backend);
    unblocked->set_viewport(0, 0, 32, 32);
    require(cc_mw3_re::testing::observe_producer_views(*unblocked, &hold),
            "camera-nowait could not install the observer");
    unblocked->begin_drawn_frame(42, 1);
    unblocked->capture_drawn_camera(camera_history_fixture(0, 0.25f));
    unblocked->begin_gameplay_world();
    unblocked->clear(true, 0, 0, 0);
    quad(*unblocked, 4, 28, .5f, 0xffe08040);
    unblocked->end_scene();
    unblocked->end_drawn_frame(true);
    hold.frame_ended.set_value();
    require(unblocked->camera_history_state().completed_frame() == 1 && hold.ended_first,
            "ending a drawn frame waited for the render thread");
    require(cc_mw3_re::testing::observe_producer_views(*unblocked, nullptr),
            "camera-nowait could not remove the observer");
  }
  renderer.reset();
#endif
  // Unusable camera sidecars must leave the off path's read-back pixels intact.
  local_light_test_env("MW34_TEMPORAL_INPUTS", "0");
  require(!zcls::interp::camera_history_enabled(),
          "camera-off interp history stayed enabled after temporal renderers destroyed");
  std::array<std::vector<std::uint32_t>, 2> images;
  for (unsigned sidecars = 0; sidecars < 2; ++sidecars) {
    auto off = make_check_renderer(window, backend);
    require(!zcls::interp::camera_history_enabled(), "camera-off renderer enabled interp history");
    off->set_viewport(0, 0, 32, 32);
    if (sidecars) {
      off->begin_drawn_frame(42, 1);
      off->capture_drawn_camera({});
    }
    off->clear(true, 0, 0, 0);
    quad(*off, 4, 28, .5f, 0xffe08040);
    off->end_scene();
    if (sidecars) off->end_drawn_frame();
    int width{}, height{};
    require(off->read_back(&images[sidecars], &width, &height), "camera-off readback failed");
    require(off->camera_history_state().completed_frame() == 0, "camera-off advanced history");
  }
  require(images[0] == images[1], "camera-off changed guest pixels");
  std::fprintf(stderr, "camera-bridge: configuration, ordered completion and off bytes passed\n");
}
