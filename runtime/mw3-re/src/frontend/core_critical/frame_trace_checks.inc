// Live Vulkan/adapter frame trace verification (included inside adapter_checks.cpp).
// Covers direct DXGI, WSI, and threaded WSI CPU/GPU correlation, pixel parity,
// calibration, isolated output safety, failure cleanup, overflow, and incomplete data.

namespace ft_checks {
namespace ft = cc_mw3_re::frame_trace;
namespace vkt = mw34::vkscene::trace;

#ifndef _WIN32
inline bool steady_clock_host_now(void *, std::uint64_t *out_ticks) noexcept {
  if (out_ticks == nullptr)
    return false;
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  *out_ticks = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
  return true;
}
#endif

inline ft::ClockSource make_live_clock_source() noexcept {
#ifdef _WIN32
  return ft::make_windows_clock_source();
#else
  ft::ClockSource cs{};
  cs.host_now = &steady_clock_host_now;
  cs.host_frequency_hz = 1000000000ULL;
  return cs;
#endif
}

struct ByteVectorSink {
  std::vector<std::uint8_t> bytes;
};

inline bool byte_vector_sink_write(void *ctx, const std::uint8_t *data,
                                   std::size_t size,
                                   std::size_t *out_written) noexcept {
  auto *sink = static_cast<ByteVectorSink *>(ctx);
  try {
    sink->bytes.insert(sink->bytes.end(), data, data + size);
  } catch (...) {
    if (out_written != nullptr)
      *out_written = 0u;
    return false;
  }
  if (out_written != nullptr)
    *out_written = size;
  return true;
}

struct ScopedTempTraceDir {
  std::filesystem::path dir;
  ScopedTempTraceDir() {
    static std::atomic<std::uint64_t> seq{1u};
    const auto base = std::filesystem::temp_directory_path();
    const auto tick = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto id = seq.fetch_add(1u, std::memory_order_relaxed);
    dir = base / ("mw3_cc_ft_" + std::to_string(tick) + "_" + std::to_string(id));
    std::error_code ec;
    require(std::filesystem::create_directory(dir, ec) && !ec,
            "check_frame_trace: could not create isolated temp directory");
  }
  ~ScopedTempTraceDir() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }
  ScopedTempTraceDir(const ScopedTempTraceDir &) = delete;
  ScopedTempTraceDir &operator=(const ScopedTempTraceDir &) = delete;
};

inline std::vector<std::uint8_t> read_file_bytes(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  require(in.is_open(), "check_frame_trace: could not open written trace file");
  const auto end_pos = in.tellg();
  require(end_pos > 0, "check_frame_trace: written trace file is empty");
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(end_pos));
  in.seekg(0, std::ios::beg);
  in.read(reinterpret_cast<char *>(bytes.data()),
          static_cast<std::streamsize>(bytes.size()));
  require(in.good(), "check_frame_trace: failed to read written trace bytes");
  return bytes;
}

void check_hud_reuse(SDL_Window *window, sdlfe::RendererBackend backend,
                     const sdlfe::CoreCriticalQuality &quality, bool threaded) {
  ft::Recorder recorder(65536u, ft_checks::make_live_clock_source());
  {
    ft::ScopedActiveRecorder active(&recorder);
    auto renderer = make_check_renderer(window, backend, quality);
    renderer->set_viewport(0, 0, 64, 64);

    std::vector<std::uint8_t> glyph(64 * 64 * 4, 255);
    int32_t handle = renderer->create_texture(64, 64, glyph.data(), 4);

    std::vector<std::uint32_t> captured_pixels[2];
    int width = 0, height = 0;
    for (std::uint64_t frame = 1u; frame <= 2u; ++frame) {
      ft::ScopedContext frame_ctx(frame, 0u, 0u, ft::ThreadRole::Main);
      renderer->clear(true, 0, 0, 0);
      if (frame == 2u) {
        for (std::size_t i = 1; i < glyph.size(); i += 4) {
          glyph[i] = 0; // Set green channel to zero
        }
        renderer->update_texture(handle, 64, 64, glyph.data());
      }
      renderer->prepare_hud_textures({handle});
      renderer->begin_scene();
      platform::DrawState hud{};
      hud.texture = handle;
      hud.sharp = hud.blend = hud.depth_always = true;
      hud.depth_write = false;
      hud.address_u = hud.address_v = 3;
      quad(*renderer, 0, 64, 0, 0xffffffff, hud);
      renderer->end_scene();

      if (frame == 1u) {
        require(renderer->read_back(&captured_pixels[0], &width, &height) && width == 64 &&
                    height == 64 && captured_pixels[0].size() == 64u * 64u,
                "check_hud_reuse: first frame readback failed");
      } else {
        require(renderer->read_back(&captured_pixels[1], &width, &height) && width == 64 &&
                    height == 64 && captured_pixels[1].size() == 64u * 64u,
                "check_hud_reuse: second frame readback failed");
      }
    }

    // Compare center pixels across frames
    require(captured_pixels[0][64 * 32 + 32] != captured_pixels[1][64 * 32 + 32],
            "check_hud_reuse: center pixels are the same across frames");

    renderer->prepare_canvas_textures({});
    for (unsigned step = 0; step < 5; ++step) {
      ft::ScopedContext frame_ctx(step + 3u, 0u, 0u, ft::ThreadRole::Main);
      renderer->clear(true, 0, 0, 0);
      platform::DrawState state{};
      if (step == 2 || step == 4) {
        state.texture = handle;
        state.sharp = true;
        renderer->prepare_hud_textures({handle});
      }
      renderer->begin_scene();
      quad(*renderer, 0, 64, 0, 0xffffffff, state);
      renderer->end_scene();
      SDL_PumpEvents();
      renderer->present();
      renderer->drain();
    }
    // Step 3 retires the HUD storage so step 4 must preflight again.
    const auto second = renderer->create_texture(64, 64, glyph.data(), 4);
    renderer->prepare_hud_textures({handle, second});
    renderer->prepare_hud_textures({handle});
    renderer->release_texture(second);
    renderer->release_texture(handle);
    renderer->prepare_canvas_textures({});
    renderer->drain();
    renderer.reset();
  }
  recorder.finalize();

  unsigned calls = 0;
  for (unsigned i = 0; i < recorder.published_record_count(); ++i) {
    const auto &r = recorder.records()[i];
    if (static_cast<ft::EventKind>(r.kind) == ft::EventKind::Scope &&
        r.aux0 == vkt::kVkScopePrepareCanvasTextures) {
      ++calls;
    }
  }
  require(calls == (threaded ? 7u : 8u), "HUD reuse or skipped frame retirement mismatch");
}

inline std::vector<std::uint32_t>
run_deterministic_trace_scene(SDL_Window *window,
                              sdlfe::RendererBackend backend,
                              const sdlfe::CoreCriticalQuality &quality,
                              bool emit_frame_scopes) {
  auto renderer = make_check_renderer(window, backend, quality);
  renderer->set_viewport(0, 0, 64, 64);

  std::vector<std::uint8_t> glyph(64 * 64 * 4, 0);
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 32; ++x) {
      glyph[(y * 64 + x) * 4 + 1] = (x + y / 2 < 28) ? 255 : 0;
      glyph[(y * 64 + x) * 4 + 3] = 255;
    }
  const platform::TLVertex diagonal[] = {
      {33, 1, .5f, 1, 0xffffffff, 0, 0, 0},
      {63, 56, .5f, 1, 0xffffffff, 0, 0, 0},
      {33, 63, .5f, 1, 0xffffffff, 0, 0, 0}};

  std::vector<std::uint32_t> captured_pixels;
  int width = 0, height = 0;
  for (std::uint64_t frame = 1u; frame <= 2u; ++frame) {
    std::optional<ft::ScopedContext> frame_ctx;
    std::optional<ft::ScopedEvent> frame_ev;
    if (emit_frame_scopes) {
      frame_ctx.emplace(frame, 0u, 0u, ft::ThreadRole::Main);
      frame_ev.emplace(ft::EventKind::Frame, true);
    }
    renderer->clear(true, 12, 24, 48);
    renderer->begin_scene();
    renderer->draw(platform::Primitive::kFan, diagonal, 3, {});
    renderer->end_scene();

    platform::DrawState hud{};
    hud.texture = renderer->create_texture(64, 64, glyph.data(), 4);
    hud.sharp = hud.blend = hud.depth_always = true;
    hud.depth_write = false;
    hud.address_u = hud.address_v = 3;
    quad(*renderer, 0, 64, 0, 0xffffffff, hud);
    renderer->release_texture(hud.texture);

    if (frame == 1u) {
      require(renderer->read_back(&captured_pixels, &width, &height) &&
                  width == 64 && height == 64 &&
                  captured_pixels.size() == 64u * 64u,
              "check_frame_trace: deterministic scene readback failed");
    }
    const auto before = renderer->presentation_count();
    for (int i = 0; i < 30 && renderer->presentation_count() == before; ++i) {
      SDL_PumpEvents();
      renderer->present();
      SDL_Delay(10);
    }
    require(renderer->presentation_count() > before,
            "check_frame_trace: deterministic scene did not present");
  }
  require(renderer->quality_statistics().fxaa_passes > 0,
          "check_frame_trace: FXAA quality pass did not execute");
  renderer->drain();
  renderer.reset();
  return captured_pixels;
}

inline void verify_live_trace_records(const ft::Recorder &recorder,
                                      sdlfe::RendererBackend backend,
                                      bool expect_worker) {
  const std::uint32_t bad_session_bits =
      ft::to_mask(ft::SessionFlags::Invalid) |
      ft::to_mask(ft::SessionFlags::Overflow) |
      ft::to_mask(ft::SessionFlags::AllocationFailed) |
      ft::to_mask(ft::SessionFlags::UnjoinedWriters) |
      ft::to_mask(ft::SessionFlags::IncompleteRecords);
  require(recorder.is_finalized() && !recorder.is_invalid() &&
              !recorder.has_overflow() && recorder.dropped_count() == 0u &&
              (recorder.session_flags() & bad_session_bits) == 0u &&
              recorder.session_end_tick() >= recorder.session_begin_tick(),
          "check_frame_trace: invalid or non-monotonic finalized session");

  const std::uint32_t cov = recorder.coverage_mask();
  require((cov & ft::to_mask(ft::CoverageFlags::CpuOnly)) != 0u &&
              (cov & ft::to_mask(ft::CoverageFlags::CompleteDiagnosis)) == 0u,
          "check_frame_trace: unexpected coverage flags");

  const std::size_t count = recorder.published_record_count();
  const ft::TraceRecord *recs = recorder.records();
  require(count > 0u && recs != nullptr,
          "check_frame_trace: live trace produced zero records");

  std::unordered_set<std::uint64_t> seen_ids;
  seen_ids.reserve(count * 2u);
  struct RecInfo {
    std::uint64_t eid = 0u, fid = 0u;
    std::uint32_t tid = 0u;
    std::uint16_t role = 0u;
  };
  std::unordered_map<std::uint64_t, RecInfo> vk_records;
  std::unordered_map<std::uint64_t, std::uint64_t> vk_submit_eids;
  std::unordered_map<std::uint64_t, std::unordered_set<std::uint64_t>>
      frame_subs;

  bool saw_frame1 = false, saw_frame2 = false;
  bool saw_wait_ok = false, saw_shutdown_idle = false;
  bool saw_present_ok = false, saw_acquire = false;
  bool saw_gpu_scene = false, saw_gpu_quality = false, saw_gpu_present = false;
  bool saw_gpu_disabled = false, saw_cal_unavail = false;
  bool saw_worker_frame_corr = false;
  std::uint32_t main_tid = 0u, worker_tid = 0u;
  std::size_t w_enq = 0u, w_deq = 0u, w_exec = 0u, w_vk_sub = 0u;
  std::vector<const ft::TraceRecord *> gpu_ok_ranges, cal_samples;

  for (std::size_t i = 0u; i < count; ++i) {
    const ft::TraceRecord &r = recs[i];
    require(r.event_id != 0u && seen_ids.insert(r.event_id).second &&
                r.thread_index != 0u,
            "check_frame_trace: invalid event_id or thread_index");

    const auto kind = static_cast<ft::EventKind>(r.kind);
    const auto status = static_cast<ft::EventStatus>(r.status);
    const auto unit = static_cast<ft::TickUnit>(r.unit);
    const auto role = static_cast<ft::ThreadRole>(r.thread_role);
    const bool ok_or_unc =
        (status == ft::EventStatus::Ok || status == ft::EventStatus::Uncertain);

    if (unit == ft::TickUnit::HostTicks &&
        kind != ft::EventKind::ModelAggregate &&
        (r.flags & (ft::to_mask(ft::SampleFlags::UnsupportedClock) |
                    ft::to_mask(ft::SampleFlags::ClockReadFailed))) == 0u) {
      require(r.end_tick >= r.begin_tick,
              "check_frame_trace: non-monotonic host event ticks");
    }

    if (kind == ft::EventKind::Frame) {
      if (r.frame_id == 1u) {
        saw_frame1 = true;
        main_tid = r.thread_index;
      } else if (r.frame_id == 2u) {
        saw_frame2 = true;
      }
    } else if (kind == ft::EventKind::WorkerEnqueue) {
      require(r.job_id > 0u, "check_frame_trace: WorkerEnqueue missing job_id");
      ++w_enq;
    } else if (kind == ft::EventKind::WorkerDequeue ||
               kind == ft::EventKind::WorkerExecute) {
      require(r.job_id > 0u && role == ft::ThreadRole::RenderWorker,
              "check_frame_trace: worker record missing RenderWorker role/job");
      worker_tid = r.thread_index;
      if (kind == ft::EventKind::WorkerDequeue)
        ++w_deq;
      else
        ++w_exec;
    } else if (kind == ft::EventKind::VulkanRecord &&
               unit == ft::TickUnit::HostTicks) {
      require(r.submission_id > 0u,
              "check_frame_trace: VulkanRecord missing submission_id");
      vk_records[r.submission_id] = {r.event_id, r.frame_id, r.thread_index,
                                     r.thread_role};
    } else if (kind == ft::EventKind::VulkanSubmit &&
               unit == ft::TickUnit::HostTicks) {
      require(r.submission_id > 0u && ok_or_unc &&
                  r.aux1 == static_cast<std::uint32_t>(VK_SUCCESS),
              "check_frame_trace: CPU VulkanSubmit failed or missing ID");
      const auto rec_it = vk_records.find(r.submission_id);
      require(rec_it != vk_records.end() && rec_it->second.eid < r.event_id,
              "check_frame_trace: VulkanSubmit not preceded by VulkanRecord");
      vk_submit_eids[r.submission_id] = r.event_id;
      if (r.frame_id > 0u)
        frame_subs[r.frame_id].insert(r.submission_id);
      if (role == ft::ThreadRole::RenderWorker) {
        ++w_vk_sub;
        if (r.frame_id == 1u || r.frame_id == 2u)
          saw_worker_frame_corr = true;
      }
    } else if (kind == ft::EventKind::VulkanSubmit &&
               unit == ft::TickUnit::GpuTicks) {
      require(status != ft::EventStatus::Invalid,
              "check_frame_trace: clean run emitted invalidated GPU range");
      const auto sub_it = vk_submit_eids.find(r.submission_id);
      const auto rec_it = vk_records.find(r.submission_id);
      require(sub_it != vk_submit_eids.end() && sub_it->second < r.event_id &&
                  rec_it != vk_records.end() &&
                  r.parent_id == rec_it->second.eid &&
                  r.frame_id == rec_it->second.fid &&
                  r.thread_index == rec_it->second.tid &&
                  r.thread_role == rec_it->second.role,
              "check_frame_trace: GPU range retirement order or context mismatch");
      const auto rk = static_cast<vkt::GpuRangeKind>(r.aux0 & 0xFFFFu);
      if (rk == vkt::GpuRangeKind::Scene)
        saw_gpu_scene = true;
      else if (rk == vkt::GpuRangeKind::InlineQuality ||
               rk == vkt::GpuRangeKind::SeparateQuality)
        saw_gpu_quality = true;
      else if (rk == vkt::GpuRangeKind::PresentResident ||
               rk == vkt::GpuRangeKind::PresentUpload)
        saw_gpu_present = true;
      if (status == ft::EventStatus::Ok) {
        const std::uint32_t valid_bits = (r.aux0 >> 16u) & 0xFFFFu;
        float period_ns = 0.0f;
        std::memcpy(&period_ns, &r.aux1, sizeof(period_ns));
        require(valid_bits > 0u && valid_bits <= 64u &&
                    std::isfinite(period_ns) && period_ns > 0.0f,
                "check_frame_trace: invalid GPU timestamp metadata");
        gpu_ok_ranges.push_back(&r);
      }
    } else if (kind == ft::EventKind::VulkanWait) {
      require(ok_or_unc && r.aux1 == static_cast<std::uint32_t>(VK_SUCCESS),
              "check_frame_trace: VulkanWait failed on clean run");
      saw_wait_ok = true;
      if (static_cast<vkt::WaitKind>(r.aux0) ==
          vkt::WaitKind::DeviceWaitIdleShutdown)
        saw_shutdown_idle = true;
    } else if (kind == ft::EventKind::VulkanAcquire) {
      saw_acquire = true;
    } else if (kind == ft::EventKind::VulkanPresent) {
      const auto path = static_cast<vkt::PresentPath>(r.aux0 & 0xFFFFu);
      if (backend == sdlfe::RendererBackend::core_critical_wsi) {
        require(path == vkt::PresentPath::ResidentWsi ||
                    path == vkt::PresentPath::UploadWsi,
                "check_frame_trace: WSI present reported non-WSI PresentPath");
      } else {
        require(path == vkt::PresentPath::ResidentDxgi ||
                    path == vkt::PresentPath::UploadDxgi,
                "check_frame_trace: DXGI present reported non-DXGI PresentPath");
      }
      if (ok_or_unc)
        saw_present_ok = true;
    } else if (kind == ft::EventKind::ClockCalibration &&
               unit == ft::TickUnit::GpuTicks) {
      cal_samples.push_back(&r);
    } else if (kind == ft::EventKind::Marker) {
      const auto reason = static_cast<vkt::MarkerReason>(r.aux0);
      if (reason == vkt::MarkerReason::GpuTimestampsDisabledCapability ||
          reason == vkt::MarkerReason::GpuTimestampsDisabledPoolAlloc)
        saw_gpu_disabled = true;
      else if (reason == vkt::MarkerReason::CalibrationUnavailable)
        saw_cal_unavail = true;
    }
  }

  for (std::size_t i = 0u; i < count; ++i) {
    if (recs[i].parent_id != 0u) {
      require(recs[i].parent_id != recs[i].event_id &&
                  seen_ids.find(recs[i].parent_id) != seen_ids.end(),
              "check_frame_trace: dangling or self-referential parent_id");
    }
  }

  require(saw_frame1 && saw_frame2 && saw_wait_ok && saw_shutdown_idle &&
              saw_present_ok,
          "check_frame_trace: missing Frame, VulkanWait, shutdown idle, or present");
  if (backend == sdlfe::RendererBackend::core_critical_wsi)
    require(saw_acquire, "check_frame_trace: WSI path missing VulkanAcquire");

  bool multi_sub_frame = false;
  for (const auto &[fid, subs] : frame_subs) {
    (void)fid;
    if (subs.size() >= 2u) {
      multi_sub_frame = true;
      break;
    }
  }
  require(multi_sub_frame,
          "check_frame_trace: expected multiple submissions in at least one frame");

  if (!saw_gpu_disabled) {
    require((cov & ft::to_mask(ft::CoverageFlags::GpuTimestamps)) != 0u,
            "check_frame_trace: GpuTimestamps coverage flag missing");
    require(saw_gpu_scene && saw_gpu_quality && saw_gpu_present,
            "check_frame_trace: missing scene, quality, or present GPU range");

    if (!cal_samples.empty()) {
      auto to_cal = [](const ft::TraceRecord &r) {
        ft::CalibratedClockSample s{};
        s.host_tick = r.begin_tick;
        s.device_tick = r.end_tick;
        s.max_deviation_ns = r.thread_kernel_delta;
        s.device_domain = ft::ClockDomain::Device;
        s.host_domain = ft::ClockDomain::HostQpc;
        s.valid = (static_cast<ft::EventStatus>(r.status) == ft::EventStatus::Ok);
        return s;
      };
      bool saw_before = false, saw_after = false;
      const ft::TraceRecord *sess_start = nullptr, *sess_end = nullptr;
      for (const ft::TraceRecord *c : cal_samples) {
        const auto ph =
            static_cast<vkt::CalibrationPhase>((c->aux0 >> 16u) & 0xFFFFu);
        if (ph == vkt::CalibrationPhase::BeforeWindow)
          saw_before = true;
        else if (ph == vkt::CalibrationPhase::AfterWindow)
          saw_after = true;
        else if (ph == vkt::CalibrationPhase::SessionStart)
          sess_start = c;
        else if (ph == vkt::CalibrationPhase::SessionEnd)
          sess_end = c;
      }
      require(saw_before && saw_after,
              "check_frame_trace: missing BeforeWindow/AfterWindow calibration");

      std::size_t converted = 0u;
      for (const ft::TraceRecord *g : gpu_ok_ranges) {
        ft::GpuTimestampConfig cfg{};
        cfg.timestamp_valid_bits = (g->aux0 >> 16u) & 0xFFFFu;
        float period_ns = 0.0f;
        std::memcpy(&period_ns, &g->aux1, sizeof(period_ns));
        cfg.timestamp_period_ns = static_cast<double>(period_ns);
        cfg.host_frequency_hz = recorder.clock_source().host_frequency_hz;

        const ft::TraceRecord *before_cal = nullptr, *after_cal = nullptr;
        const std::uint64_t sub_eid = vk_submit_eids[g->submission_id];
        for (const ft::TraceRecord *c : cal_samples) {
          const auto ph =
              static_cast<vkt::CalibrationPhase>((c->aux0 >> 16u) & 0xFFFFu);
          if (c->event_id < sub_eid &&
              (ph == vkt::CalibrationPhase::BeforeWindow ||
               ph == vkt::CalibrationPhase::SessionStart)) {
            if (c->submission_id == g->submission_id || before_cal == nullptr ||
                before_cal->submission_id != g->submission_id) {
              before_cal = c;
            }
          } else if (c->event_id > sub_eid && c->event_id < g->event_id &&
                     ph == vkt::CalibrationPhase::AfterWindow) {
            after_cal = c;
          }
        }
        auto try_conv = [&](const ft::TraceRecord *b,
                            const ft::TraceRecord *a) -> bool {
          if (b == nullptr || a == nullptr)
            return false;
          const auto conv = ft::convert_gpu_interval_offline(
              cfg, to_cal(*b), to_cal(*a), g->begin_tick, g->end_tick);
          return conv.valid && conv.status == ft::GpuTimeStatus::Ok &&
                 std::isfinite(conv.gpu_duration_ns) &&
                 conv.gpu_duration_ns >= 0.0;
        };
        if (try_conv(before_cal, after_cal) || try_conv(sess_start, sess_end))
          ++converted;
      }
      require(converted > 0u,
              "check_frame_trace: calibrated GPU ranges failed offline conversion");
    } else {
      require(saw_cal_unavail,
              "check_frame_trace: missing calibration without explicit unavailable marker");
    }
  }

  if (expect_worker) {
    require(w_enq > 0u && w_deq > 0u && w_exec > 0u && w_vk_sub > 0u &&
                worker_tid != 0u && worker_tid != main_tid &&
                saw_worker_frame_corr,
            "check_frame_trace: threaded path missing worker execution or correlation");
  }
}

inline void check_opt_out_and_scored_exclusion() {
  require(!ft::is_enabled(), "check_frame_trace: trace must be opt-in only");
  ft::TraceAdmissionInput in{};
  in.windows_platform = in.diagnostic_vulkan_wsi = in.write_dir_explicit = true;
  in.write_dir = "C:\\trace_out";
  for (const char *off : {static_cast<const char *>(nullptr), "", "0"}) {
    in.env_value = off;
    require(ft::evaluate_trace_admission(in).action ==
                ft::TraceAdmissionAction::Disabled,
            "check_frame_trace: opt-out admission failed");
  }
  in.env_value = "1";
  in.benchmark_run = true;
  const auto decision = ft::evaluate_trace_admission(in);
  require(decision.action == ft::TraceAdmissionAction::RejectBenchmark &&
              decision.reason != nullptr && !ft::is_enabled(),
          "check_frame_trace: scored-run exclusion failed");
}

inline void check_dxgi_present_exception_propagation() {
  require(!ft::is_enabled(),
          "check_frame_trace: dxgi_present check requires disabled initial state");
  {
    vkt::VkFrameTrace trace;
    bool caught = false;
    try {
      (void)trace.dxgi_present(vkt::PresentPath::ResidentDxgi, 11u, []() -> bool {
        throw std::runtime_error("synthetic dxgi present throw off");
      });
    } catch (const std::runtime_error &error) {
      caught = std::string_view(error.what()) == "synthetic dxgi present throw off";
    }
    require(caught && !ft::is_enabled(),
            "check_frame_trace: dxgi_present did not propagate exception when disabled");
  }

  {
    ft::Recorder rec(16u, make_live_clock_source());
    bool caught = false;
    {
      ft::ScopedActiveRecorder active(&rec);
      require(ft::is_enabled() && active.is_published(),
              "check_frame_trace: dxgi_present recorder failed to publish");
      vkt::VkFrameTrace trace;
      try {
        (void)trace.dxgi_present(vkt::PresentPath::UploadDxgi, 42u, []() -> bool {
          throw std::runtime_error("synthetic dxgi present throw on");
        });
      } catch (const std::runtime_error &error) {
        caught = std::string_view(error.what()) == "synthetic dxgi present throw on";
      }
    }
    rec.finalize();
    require(caught && !ft::is_enabled() && rec.is_finalized() && !rec.is_invalid() &&
                (rec.session_flags() &
                 (ft::to_mask(ft::SessionFlags::UnjoinedWriters) |
                  ft::to_mask(ft::SessionFlags::IncompleteRecords))) == 0u &&
                rec.published_record_count() == 1u && rec.records() != nullptr,
            "check_frame_trace: dxgi_present throw left invalid finalized recorder");
    const ft::TraceRecord &r = rec.records()[0];
    require(static_cast<ft::EventKind>(r.kind) == ft::EventKind::VulkanPresent &&
                static_cast<ft::EventStatus>(r.status) == ft::EventStatus::Failed &&
                r.submission_id == 42u &&
                r.aux0 == static_cast<std::uint32_t>(vkt::PresentPath::UploadDxgi) &&
                r.aux1 == 1u,
            "check_frame_trace: dxgi_present throw did not record failed VulkanPresent");
  }
}

inline void check_explicit_write_dir_admission() {
  const char *synthetic_profile = "C:\\Users\\example\\AppData\\Roaming\\MechWarrior 3";
  auto eval_with_fallback = [&](std::string write_dir, bool write_dir_explicit) {
    if (write_dir.empty())
      write_dir = synthetic_profile;
    ft::TraceAdmissionInput in{};
    in.env_value = "1";
    in.windows_platform = true;
    in.diagnostic_vulkan_wsi = true;
    in.write_dir_explicit = write_dir_explicit;
    in.write_dir = write_dir.c_str();
    in.local_drive_verified = true;
    return ft::evaluate_trace_admission(in);
  };

  std::string write_dir;
  bool write_dir_explicit = false;
  require(!ft::apply_explicit_write_dir(write_dir, write_dir_explicit, "") &&
              write_dir.empty() && !write_dir_explicit,
          "check_frame_trace: empty --write-dir must not set explicit intent");
  require(eval_with_fallback(write_dir, write_dir_explicit).action ==
              ft::TraceAdmissionAction::WarnAndDisable,
          "check_frame_trace: empty --write-dir with profile fallback was admitted");

  require(ft::apply_explicit_write_dir(write_dir, write_dir_explicit, "C:\\trace_out") &&
              write_dir_explicit && write_dir == "C:\\trace_out",
          "check_frame_trace: valid --write-dir did not set explicit intent");
  require(eval_with_fallback(write_dir, write_dir_explicit).action ==
              ft::TraceAdmissionAction::Enable,
          "check_frame_trace: valid explicit --write-dir was not admitted");

  require(!ft::apply_explicit_write_dir(write_dir, write_dir_explicit, "") &&
              write_dir.empty() && !write_dir_explicit,
          "check_frame_trace: repeated empty --write-dir did not clear explicit intent");
  require(eval_with_fallback(write_dir, write_dir_explicit).action ==
              ft::TraceAdmissionAction::WarnAndDisable,
          "check_frame_trace: repeated empty --write-dir with fallback was admitted");

  require(ft::apply_explicit_write_dir(write_dir, write_dir_explicit, "C:\\trace_out_2") &&
              write_dir_explicit && write_dir == "C:\\trace_out_2" &&
              eval_with_fallback(write_dir, write_dir_explicit).action ==
                  ft::TraceAdmissionAction::Enable,
          "check_frame_trace: repeated valid --write-dir after empty was not admitted");
}

inline void check_trace_completeness_inspection() {
  const ft::ClockSource valid_clocks = make_live_clock_source();
  const std::uint32_t full_cov =
      ft::to_mask(ft::CoverageFlags::CpuOnly) | ft::to_mask(ft::CoverageFlags::GpuTimestamps);

  // Negative case: valid clocks, GPU timestamp coverage, no degradation flags.
  {
    ft::Recorder rec(16u, valid_clocks, full_cov);
    require(rec.record_aggregate(ft::EventKind::ModelAggregate, 10u, 1u, 0u, 0u),
            "check_frame_trace: completeness baseline record failed");
    rec.finalize();
    const auto c = ft::inspect_trace_completeness(rec);
    require(!c.is_incomplete() && !c.clock_unavailable && !c.missing_gpu_timestamps &&
                !c.gpu_timestamp_unavailable && !c.calibration_missing && !c.coverage_gap,
            "check_frame_trace: complete trace was flagged incomplete");
  }

  // Positive case: missing GPU timestamp coverage.
  {
    ft::Recorder rec(16u, valid_clocks, ft::to_mask(ft::CoverageFlags::CpuOnly));
    require(rec.record_aggregate(ft::EventKind::ModelAggregate, 10u, 1u, 0u, 0u),
            "check_frame_trace: missing-gpu completeness record failed");
    rec.finalize();
    const auto c = ft::inspect_trace_completeness(rec);
    require(c.is_incomplete() && c.missing_gpu_timestamps && !c.clock_unavailable &&
                !c.gpu_timestamp_unavailable && !c.calibration_missing && !c.coverage_gap,
            "check_frame_trace: missing GPU timestamp coverage was not detected");
  }

  // Positive case: ClockUnavailable session flag.
  {
    ft::Recorder rec(16u, ft::ClockSource{}, full_cov);
    rec.finalize();
    const auto c = ft::inspect_trace_completeness(rec);
    require(c.is_incomplete() && c.clock_unavailable && !c.missing_gpu_timestamps,
            "check_frame_trace: ClockUnavailable was not detected");
  }

  // Positive cases: per-record CoverageGap, CalibrationMissing, GpuTimestampUnavailable.
  {
    ft::Recorder rec(16u, valid_clocks, full_cov);
    require(rec.record_aggregate(ft::EventKind::Marker, 0u, 1u, 0u,
                                 ft::to_mask(ft::SampleFlags::CoverageGap)),
            "check_frame_trace: CoverageGap record failed");
    rec.finalize();
    const auto c = ft::inspect_trace_completeness(rec);
    require(c.is_incomplete() && c.coverage_gap && !c.calibration_missing &&
                !c.gpu_timestamp_unavailable,
            "check_frame_trace: CoverageGap was not detected");
  }
  {
    ft::Recorder rec(16u, valid_clocks, full_cov);
    require(rec.record_aggregate(ft::EventKind::Marker, 0u, 1u, 0u,
                                 ft::to_mask(ft::SampleFlags::CalibrationMissing)),
            "check_frame_trace: CalibrationMissing record failed");
    rec.finalize();
    const auto c = ft::inspect_trace_completeness(rec);
    require(c.is_incomplete() && c.calibration_missing && !c.coverage_gap &&
                !c.gpu_timestamp_unavailable,
            "check_frame_trace: CalibrationMissing was not detected");
  }
  {
    ft::Recorder rec(16u, valid_clocks, full_cov);
    require(rec.record_aggregate(ft::EventKind::Marker, 0u, 1u, 0u,
                                 ft::to_mask(ft::SampleFlags::GpuTimestampUnavailable)),
            "check_frame_trace: GpuTimestampUnavailable record failed");
    rec.finalize();
    const auto c = ft::inspect_trace_completeness(rec);
    require(c.is_incomplete() && c.gpu_timestamp_unavailable && !c.coverage_gap &&
                !c.calibration_missing,
            "check_frame_trace: GpuTimestampUnavailable was not detected");
  }
}

inline void check_submission_id_uniqueness_across_renderers() {
  require(!ft::is_enabled(),
          "check_frame_trace: submission-id check requires disabled initial state");
  ft::Recorder rec(32u, make_live_clock_source());
  std::uint64_t first_sub = 0u;
  std::uint64_t second_sub = 0u;
  {
    ft::ScopedActiveRecorder active(&rec);
    require(ft::is_enabled() && active.is_published(),
            "check_frame_trace: submission-id recorder failed to publish");
    {
      vkt::VkFrameTrace first_renderer;
      vkt::VkFrameTrace::ScopedRecord scope(first_renderer, vkt::Stream::Scene,
                                            vkt::SubmissionKind::Scene);
      first_sub = scope.submission_id();
      require(scope.submit([]() noexcept { return VK_SUCCESS; }) == VK_SUCCESS,
              "check_frame_trace: first renderer synthetic submit failed");
    }
    {
      vkt::VkFrameTrace recreated_renderer;
      vkt::VkFrameTrace::ScopedRecord scope(
          recreated_renderer, vkt::Stream::Scene, vkt::SubmissionKind::Scene);
      second_sub = scope.submission_id();
      require(scope.submit([]() noexcept { return VK_SUCCESS; }) == VK_SUCCESS,
              "check_frame_trace: recreated renderer synthetic submit failed");
    }
  }
  rec.finalize();
  require(!ft::is_enabled() && rec.is_finalized() && !rec.is_invalid() &&
              first_sub > 0u && second_sub > first_sub &&
              rec.published_record_count() == 4u && rec.records() != nullptr,
          "check_frame_trace: submission_id did not stay unique/increasing across renderers");
  const ft::TraceRecord *recs = rec.records();
  require(static_cast<ft::EventKind>(recs[0].kind) == ft::EventKind::VulkanRecord &&
              static_cast<ft::EventKind>(recs[1].kind) == ft::EventKind::VulkanSubmit &&
              static_cast<ft::EventKind>(recs[2].kind) == ft::EventKind::VulkanRecord &&
              static_cast<ft::EventKind>(recs[3].kind) == ft::EventKind::VulkanSubmit &&
              recs[0].submission_id == first_sub && recs[1].submission_id == first_sub &&
              recs[2].submission_id == second_sub && recs[3].submission_id == second_sub,
          "check_frame_trace: recorded submission_ids mismatched across recreated renderers");
}

inline void check_failure_overflow_and_incomplete(
    SDL_Window *window, sdlfe::RendererBackend backend,
    const sdlfe::CoreCriticalQuality &quality,
    const std::vector<std::uint32_t> &baseline_pixels,
    const std::vector<std::uint8_t> &valid_bytes) {
  const ft::ClockSource clocks = make_live_clock_source();

  // 1. Live construction failure cleanup: exception unpublishes and finalizes cleanly.
  {
    ft::Recorder fail_rec(256u, clocks);
    bool rejected = false;
    {
      ft::ScopedActiveRecorder active(&fail_rec);
      require(ft::is_enabled() && active.is_published(),
              "check_frame_trace: failure-cleanup recorder failed to publish");
      try {
        auto bad = make_check_renderer(window, backend,
                                       sdlfe::CoreCriticalQuality{"smaa", "1"});
      } catch (const std::exception &error) {
        rejected = std::string_view(error.what()).find("--cc-") == 0;
      }
    }
    fail_rec.finalize();
    require(rejected && !ft::is_enabled() && !fail_rec.is_invalid() &&
                (fail_rec.session_flags() &
                 (ft::to_mask(ft::SessionFlags::UnjoinedWriters) |
                  ft::to_mask(ft::SessionFlags::IncompleteRecords))) == 0u,
            "check_frame_trace: failure cleanup left invalid or active trace state");
  }

  // 2. Live overflow: tiny capacity keeps pixels identical and marks trace invalid.
  {
    ft::Recorder tiny_rec(4u, clocks);
    std::vector<std::uint32_t> overflow_pixels;
    {
      ft::ScopedActiveRecorder active(&tiny_rec);
      require(active.is_published(),
              "check_frame_trace: overflow recorder failed to publish");
      overflow_pixels =
          run_deterministic_trace_scene(window, backend, quality, true);
    }
    tiny_rec.finalize();
    require(!ft::is_enabled() && overflow_pixels == baseline_pixels &&
                tiny_rec.has_overflow() && tiny_rec.is_invalid() &&
                tiny_rec.dropped_count() > 0u,
            "check_frame_trace: live overflow altered pixels or missed invalid state");

    ByteVectorSink overflow_sink{};
    const auto ser = ft::serialize_trace(tiny_rec, &byte_vector_sink_write,
                                         &overflow_sink);
    ft::DecodedTrace decoded{};
    require(!ser.ok && ser.status == ft::OutputStatus::RecorderInvalid &&
                ft::decode_trace_bytes(overflow_sink.bytes.data(),
                                       overflow_sink.bytes.size(),
                                       decoded) == ft::DecodeStatus::Ok &&
                !decoded.trace_valid &&
                decoded.footer.completion_state == ft::kCompletionInvalidMagic &&
                decoded.footer.dropped_count > 0u,
            "check_frame_trace: serialized live overflow trace not marked invalid");
  }

  // 3. Incomplete data: unfinalized recorder, unclosed slot, and truncated bytes.
  {
    ft::Recorder unfin(8u, clocks);
    ByteVectorSink sink{};
    const auto res = ft::serialize_trace(unfin, &byte_vector_sink_write, &sink);
    require(!res.ok && res.status == ft::OutputStatus::RecorderNotFinalized,
            "check_frame_trace: unfinalized recorder was serialized");
    require(unfin.reserve_slot() != ft::kInvalidSlot,
            "check_frame_trace: could not reserve slot for incomplete check");
    unfin.finalize();
    require(unfin.is_invalid() && unfin.published_record_count() == 0u &&
                (unfin.session_flags() &
                 ft::to_mask(ft::SessionFlags::IncompleteRecords)) != 0u &&
                (unfin.session_flags() &
                 ft::to_mask(ft::SessionFlags::UnjoinedWriters)) != 0u,
            "check_frame_trace: unclosed record slot not flagged incomplete");
  }
  ft::DecodedTrace trunc{};
  require(valid_bytes.size() > ft::kFileHeaderBytes + ft::kFileFooterBytes &&
              ft::decode_trace_bytes(valid_bytes.data(), valid_bytes.size() - 1u,
                                     trunc) != ft::DecodeStatus::Ok &&
              !trunc.trace_valid,
          "check_frame_trace: truncated live trace bytes were not rejected");
}

} // namespace ft_checks

void check_frame_trace(SDL_Window *window, sdlfe::RendererBackend backend) {
  namespace ft = cc_mw3_re::frame_trace;

  ft_checks::check_opt_out_and_scored_exclusion();
  ft_checks::check_dxgi_present_exception_propagation();
  ft_checks::check_explicit_write_dir_admission();
  ft_checks::check_trace_completeness_inspection();
  ft_checks::check_submission_id_uniqueness_across_renderers();
  require(SDL_SetWindowSize(window, 64, 64) && SDL_ShowWindow(window) &&
              SDL_SyncWindow(window),
          SDL_GetError());
  const sdlfe::CoreCriticalQuality quality{"fxaa", "16"};

  ft_checks::check_hud_reuse(window, backend, quality, threaded_checks);
  require(!ft::is_enabled(), "check_frame_trace: recorder active before baseline");
  const auto baseline_pixels =
      ft_checks::run_deterministic_trace_scene(window, backend, quality, false);

  const int rounding_before = std::fegetround();
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
  const unsigned mxcsr_before = _mm_getcsr();
#endif

  ft_checks::ScopedTempTraceDir temp_dir;
#ifdef _WIN32
  ft::TraceOutputFile out_file;
  const auto preflight = out_file.preflight(temp_dir.dir.wstring().c_str());
  require(preflight.ok && preflight.status == ft::OutputStatus::Ok &&
              out_file.is_open(),
          "check_frame_trace: isolated temp output preflight failed");
#endif

  ft::Recorder live_recorder(65536u, ft_checks::make_live_clock_source());
  std::vector<std::uint32_t> traced_pixels;
  {
    ft::ScopedActiveRecorder active(&live_recorder);
    require(ft::is_enabled() && active.is_published(),
            "check_frame_trace: live recorder failed to publish");
    traced_pixels =
        ft_checks::run_deterministic_trace_scene(window, backend, quality, true);
  }
  require(!ft::is_enabled(), "check_frame_trace: live recorder did not unpublish");
  live_recorder.finalize();

  require(std::fegetround() == rounding_before,
          "check_frame_trace: tracing altered FP rounding mode");
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
  require(_mm_getcsr() == mxcsr_before,
          "check_frame_trace: tracing altered SSE MXCSR state");
#endif
  require(traced_pixels == baseline_pixels,
          "check_frame_trace: enabled vs disabled pixels were not byte-identical");

  ft_checks::verify_live_trace_records(live_recorder, backend, threaded_checks);

  std::vector<std::uint8_t> serialized_bytes;
#ifdef _WIN32
  const auto write_res = out_file.write_and_close(live_recorder);
  require(write_res.ok && write_res.status == ft::OutputStatus::Ok &&
              !out_file.is_open() && write_res.bytes_written <= ft::kMaxTraceBytes,
          "check_frame_trace: writing live trace to temp output failed");
  const auto trace_path = temp_dir.dir / ft::kFixedTraceFileNameUtf8;
  serialized_bytes = ft_checks::read_file_bytes(trace_path);

  ft::TraceOutputFile collide;
  const auto collide_res = collide.preflight(temp_dir.dir.wstring().c_str());
  require(!collide_res.ok && collide_res.status == ft::OutputStatus::Collision &&
              ft_checks::read_file_bytes(trace_path) == serialized_bytes,
          "check_frame_trace: existing trace file was not protected against overwrite");

  ft::TraceOutputFile bad_out;
  require(!bad_out.preflight((temp_dir.dir / "missing_dir").wstring().c_str()).ok &&
              !bad_out.preflight(trace_path.wstring().c_str()).ok &&
              !bad_out.preflight(L"\\\\invalid-host\\share").ok &&
              bad_out.write_and_close(live_recorder).status ==
                  ft::OutputStatus::NotPreflighted,
          "check_frame_trace: unwritable or unpreflighted output was not rejected");
#else
  ft_checks::ByteVectorSink mem_sink{};
  const auto write_res = ft::serialize_trace(
      live_recorder, &ft_checks::byte_vector_sink_write, &mem_sink);
  require(write_res.ok && write_res.status == ft::OutputStatus::Ok,
          "check_frame_trace: in-memory serialization of live trace failed");
  serialized_bytes = std::move(mem_sink.bytes);
#endif

  ft::DecodedTrace decoded{};
  require(ft::decode_trace_bytes(serialized_bytes.data(),
                                 serialized_bytes.size(),
                                 decoded) == ft::DecodeStatus::Ok &&
              decoded.trace_valid &&
              decoded.header.coverage_mask == live_recorder.coverage_mask() &&
              decoded.records.size() == live_recorder.published_record_count(),
          "check_frame_trace: decoded live trace header/footer/count mismatch");
  for (std::size_t i = 0u; i < decoded.records.size(); ++i)
    require(std::memcmp(&decoded.records[i], &live_recorder.records()[i],
                        sizeof(ft::TraceRecord)) == 0,
            "check_frame_trace: decoded live trace record bytes mismatch");
  ft_checks::check_failure_overflow_and_incomplete(
      window, backend, quality, baseline_pixels, serialized_bytes);
  std::puts("check_frame_trace: passed");
}
