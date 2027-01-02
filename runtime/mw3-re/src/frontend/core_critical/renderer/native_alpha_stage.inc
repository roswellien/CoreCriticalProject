// Synchronous arithmetic/state oracle for offline fixtures only. Production
// queues owned inputs and records compute in its existing scene submission.
bool native_alpha_available() const noexcept {
    const auto &p = screen_2d_float_controls_;
    return queue_supports_compute_ && screen_2d_rounding_supported(p) &&
           enabled_device_features_.shaderInt64 &&
           enabled_device_features_.shaderFloat64 && p.shaderRoundingModeRTEFloat32 &&
           p.shaderRoundingModeRTEFloat64 && p.shaderDenormPreserveFloat32 &&
           p.shaderDenormPreserveFloat64 && p.shaderSignedZeroInfNanPreserveFloat32 &&
           p.shaderSignedZeroInfNanPreserveFloat64;
}
std::optional<bool> native_hypot_contract_override_for_test_;
unsigned native_hypot_contract_checks_for_test_{};
void require_native_hypot_diagnostic_contract(const std::vector<std::uint32_t> &words) {
    if (!cc::geometry::alpha::diagnostic_uses_native_hypot(words))
        return;
    ++native_hypot_contract_checks_for_test_;
    const auto qualified_runtime = [] {
#if defined(_WIN32) && defined(_M_X64)
        const auto module = GetModuleHandleW(L"ucrtbase.dll");
        wchar_t path[32768]{};
        const auto length = module ? GetModuleFileNameW(module, path, 32768) : 0;
        if (!length || length >= 32768 || !GetProcAddress(module, "_hypotf"))
            return false;
        try {
            return ::platform::integrity::sha256_file(std::filesystem::path(path)) ==
                   "451c810612d344d6727d165bf859ac11b5519cd0b771d6adbad38abea30d06a2";
        } catch (const std::exception &) {
            return false;
        }
#else
        return false;
#endif
    };
    bool qualified;
    if (native_hypot_contract_override_for_test_)
        qualified = *native_hypot_contract_override_for_test_;
    else {
        static const bool runtime_qualified = qualified_runtime();
        qualified = runtime_qualified;
    }
    if (!qualified)
        throw std::runtime_error("Native alpha diagnostic requires the qualified UCRT hypotf");
}
void set_native_hypot_contract_for_test(std::optional<bool> qualified) {
    native_hypot_contract_override_for_test_ = qualified;
}
unsigned native_hypot_contract_checks_for_test() const {
    return native_hypot_contract_checks_for_test_;
}
void ensure_native_alpha_draw_modules() {
    const auto create = [&](const std::uint32_t *code, std::size_t bytes) {
        VkShaderModuleCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.codeSize = bytes;
        info.pCode = code;
        VkShaderModule shader{};
        check(f.vkCreateShaderModule(device, &info, nullptr, &shader), "native alpha draw module");
        return shader;
    };
    if (!nativeAlphaVert)
        nativeAlphaVert = create(native_alpha_vert_spv, sizeof(native_alpha_vert_spv));
    if (lighting_settings.enabled && !sunNativeAlphaVert)
        sunNativeAlphaVert = create(sun_native_alpha_vert_spv, sizeof(sun_native_alpha_vert_spv));
}
std::atomic<bool> native_alpha_ready_{};
bool native_alpha_ready() const noexcept { return native_alpha_ready_.load(); }
std::vector<std::weak_ptr<NativeAlphaOutput>> native_alpha_outputs_;
std::vector<std::shared_ptr<const NativeAlphaOutput>> native_alpha_inflight_;
std::shared_ptr<NativeAlphaRetirementQueue> native_alpha_retirements_ =
    std::make_shared<NativeAlphaRetirementQueue>();
// Registration precedes publication. Teardown can reclaim even a packet whose
// final destructor has begun on another thread but has not enqueued yet.
std::vector<std::shared_ptr<NativeAlphaRetirement>> native_alpha_retirement_records_;
void prune_native_alpha_output_registrations() {
    native_alpha_outputs_.erase(std::remove_if(native_alpha_outputs_.begin(),
                                               native_alpha_outputs_.end(),
                                               [](const auto &entry) { return entry.expired(); }),
                                native_alpha_outputs_.end());
}
std::size_t native_alpha_registration_count_for_test() const {
    return native_alpha_outputs_.size();
}
void drain_native_alpha_retirements() noexcept {
    cc::geometry::alpha::profile::Scope timer(cc::geometry::alpha::profile::retirement);
    std::shared_ptr<NativeAlphaRetirement> retired;
    {
        std::lock_guard lock(native_alpha_retirements_->mutex);
        retired = std::move(native_alpha_retirements_->head);
    }
    while (retired) {
        auto next = std::move(retired->next);
        auto free = std::move(retired->free);
        retired->free = {};
        if (free)
            free();
        retired = std::move(next);
    }
    native_alpha_retirement_records_.erase(
        std::remove_if(native_alpha_retirement_records_.begin(),
                       native_alpha_retirement_records_.end(),
                       [](const auto &item) { return !item->free; }),
        native_alpha_retirement_records_.end());
    // Keep the teardown registry bounded by live packets and scene-slot holds.
    prune_native_alpha_output_registrations();
}
std::size_t pending_native_alpha_retirements_for_test() const {
    std::lock_guard lock(native_alpha_retirements_->mutex);
    std::size_t count = 0;
    for (auto item = native_alpha_retirements_->head; item; item = item->next)
        ++count;
    return count;
}
std::shared_ptr<NativeAlphaOutput> compute_native_alpha_output(std::vector<std::uint32_t> &words,
                                                               bool retained = true) {
    cc::geometry::alpha::validate_words(words);
    require_native_hypot_diagnostic_contract(words);
    cc::geometry::alpha::materialize_diagnostic_words(words);
    const bool arithmetic = words[0] == 5985 || words[0] == 5986;
    if (retained && arithmetic)
        throw std::invalid_argument("Arithmetic rows cannot create a native alpha draw lease");
    struct RecordingScope {
        bool &value;
        bool previous;
        RecordingScope(bool &v, bool retained) : value(v), previous(v) { value = retained; }
        ~RecordingScope() { value = previous; }
    } recording(native_alpha_recording_, retained);
    settle();
    if (!device)
        init();
    if (native_alpha_retirements_->closed)
        native_alpha_retirements_ = std::make_shared<NativeAlphaRetirementQueue>();
    if (!native_alpha_available())
        return {};
    Buffer input, storage;
    VkDescriptorSetLayout set_layout{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    VkShaderModule module{};
    VkDescriptorPool pool{};
    auto cleanup = [&] {
        if (pool)
            f.vkDestroyDescriptorPool(device, pool, nullptr);
        if (pipeline)
            f.vkDestroyPipeline(device, pipeline, nullptr);
        if (module)
            f.vkDestroyShaderModule(device, module, nullptr);
        if (layout)
            f.vkDestroyPipelineLayout(device, layout, nullptr);
        if (set_layout)
            f.vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
        destroy_buffer(input);
        destroy_buffer(storage);
    };
    try {
        ensure(input, words.size() * sizeof(std::uint32_t),
               retained ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT
                        : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        if (retained) {
            ensure_device_buffer(
                storage, input.size,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                    VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                    VK_BUFFER_USAGE_TRANSFER_DST_BIT);
            if (!storage.device_local) {
                cleanup();
                return {};
            }
        }
        std::memcpy(input.mapped, words.data(), words.size() * sizeof(std::uint32_t));
        std::array<VkDescriptorSetLayoutBinding, 1> bindings{};
        for (unsigned i = 0; i < bindings.size(); ++i)
            bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT,
                           nullptr};
        VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sl.bindingCount = unsigned(bindings.size());
        sl.pBindings = bindings.data();
        check(f.vkCreateDescriptorSetLayout(device, &sl, nullptr, &set_layout),
              "native alpha set layout");
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &set_layout;
        const VkPushConstantRange packet{VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &packet;
        check(f.vkCreatePipelineLayout(device, &pl, nullptr, &layout), "native alpha layout");
        VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        sm.codeSize =
            arithmetic ? sizeof(native_alpha_math_check_comp_spv) : sizeof(native_alpha_comp_spv);
        sm.pCode = arithmetic ? native_alpha_math_check_comp_spv : native_alpha_comp_spv;
        check(f.vkCreateShaderModule(device, &sm, nullptr, &module), "native alpha shader");
        VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cp.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp.stage.module = module;
        cp.stage.pName = "main";
        cp.layout = layout;
        check(f.vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cp, nullptr, &pipeline),
              "native alpha pipeline");
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = 1;
        pi.poolSizeCount = 1;
        pi.pPoolSizes = &size;
        check(f.vkCreateDescriptorPool(device, &pi, nullptr, &pool), "native alpha pool");
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &set_layout;
        VkDescriptorSet set{};
        check(f.vkAllocateDescriptorSets(device, &ai, &set), "native alpha set");
        const auto &dispatch_buffer = retained ? storage : input;
        const std::array<VkDescriptorBufferInfo, 1> info{
            {{dispatch_buffer.buffer, 0, dispatch_buffer.size}}};
        std::array<VkWriteDescriptorSet, 1> writes{};
        for (unsigned i = 0; i < writes.size(); ++i) {
            writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            writes[i].dstSet = set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &info[i];
        }
        f.vkUpdateDescriptorSets(device, unsigned(writes.size()), writes.data(), 0, nullptr);
        check(f.vkResetCommandPool(device, commandPool, 0), "reset native alpha");
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        trace::VkFrameTrace::ScopedRecord aux_trace(vk_trace_, trace::Stream::Scene,
                                                    trace::SubmissionKind::AuxSkinProbe);
        check(f.vkBeginCommandBuffer(cmd, &begin), "begin native alpha");
        aux_trace.on_cmd_began(cmd);
        if (retained) {
            const VkBufferCopy upload{0, 0, input.size};
            f.vkCmdCopyBuffer(cmd, input.buffer, storage.buffer, 1, &upload);
            VkMemoryBarrier uploaded{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            uploaded.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            uploaded.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &uploaded, 0,
                                   nullptr, 0, nullptr);
        }
        f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0,
                                  nullptr);
        const std::uint32_t base_word = 0;
        f.vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(base_word), &base_word);
        f.vkCmdDispatch(cmd, arithmetic ? words[1] : 1, 1, 1);
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = retained ? VK_ACCESS_TRANSFER_READ_BIT |
                                               VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT |
                                               VK_ACCESS_INDEX_READ_BIT
                                         : VK_ACCESS_HOST_READ_BIT;
        f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               retained ? VK_PIPELINE_STAGE_TRANSFER_BIT |
                                              VK_PIPELINE_STAGE_VERTEX_INPUT_BIT
                                        : VK_PIPELINE_STAGE_HOST_BIT,
                               0, 1, &barrier, 0, nullptr, 0, nullptr);
        if (retained) {
            namespace abi = cc::geometry::alpha;
            std::vector<VkBufferCopy> state;
            const auto copy = [&](unsigned at, std::uint64_t count) {
                if (count)
                    state.push_back({VkDeviceSize(at) * 4, VkDeviceSize(at) * 4, count * 4});
            };
            copy(0, abi::header_words);
            copy(words[abi::polygon_offset], words[abi::polygons] * abi::polygon_words);
            copy(words[abi::camera_offset], words[abi::vertices] * 3);
            copy(words[abi::rotated_offset], words[abi::normals] * 3);
            copy(words[abi::factor_offset], words[abi::vertices]);
            copy(words[abi::record_offset], abi::capacity * 8);
            if (words[abi::refresh_cache])
                for (unsigned i = 0; i < words[abi::polygons]; ++i) {
                    const auto p = words[abi::polygon_offset] + i * abi::polygon_words;
                    if (!(words[p + abi::flags] & 256))
                        copy(words[p + abi::baked], words[p + abi::flags] & 255);
                }
            ++native_alpha_host_readbacks_;
            f.vkCmdCopyBuffer(cmd, storage.buffer, input.buffer, unsigned(state.size()),
                              state.data());
            VkMemoryBarrier readable{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            readable.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            readable.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                   0, 1, &readable, 0, nullptr, 0, nullptr);
        }
        aux_trace.on_before_cmd_end(cmd);
        const VkResult aux_end_r = f.vkEndCommandBuffer(cmd);
        aux_trace.on_cmd_ended(aux_end_r);
        check(aux_end_r, "end native alpha");
        check(f.vkResetFences(device, 1, &fence), "reset native alpha fence");
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        check(aux_trace.submit([&] { return f.vkQueueSubmit(queue, 1, &submit, fence); }),
              "submit native alpha");
        scene_pending = true;
        settle();
        const auto *mapped = static_cast<const std::uint32_t *>(input.mapped);
        if (!retained) {
            std::memcpy(words.data(), mapped, words.size() * sizeof(std::uint32_t));
        } else {
            namespace abi = cc::geometry::alpha;
            // Only state and range descriptors cross back to the CPU. Packed
            // vertices and fan indices stay in this immutable GPU allocation.
            const auto copy = [&](unsigned at, std::size_t count) {
                std::memcpy(words.data() + at, mapped + at, count * sizeof(std::uint32_t));
            };
            copy(0, abi::header_words);
            copy(words[abi::polygon_offset], words[abi::polygons] * abi::polygon_words);
            copy(words[abi::camera_offset], words[abi::vertices] * 3);
            copy(words[abi::rotated_offset], words[abi::normals] * 3);
            copy(words[abi::factor_offset], words[abi::vertices]);
            copy(words[abi::record_offset], abi::capacity * 8);
            if (words[abi::refresh_cache])
                for (unsigned i = 0; i < words[abi::polygons]; ++i) {
                    const auto p = words[abi::polygon_offset] + i * abi::polygon_words;
                    if (!(words[p + abi::flags] & 256))
                        copy(words[p + abi::baked], words[p + abi::flags] & 255);
                }
        }
        const bool accepted = arithmetic ? words[2] == 0 : words[cc::geometry::alpha::status] == 0;
        if (!accepted) {
            cleanup();
            return {};
        }
        auto output = std::make_shared<NativeAlphaOutput>();
        auto &owned_buffer = retained ? storage : input;
        output->buffer = owned_buffer.buffer;
        output->size = owned_buffer.size;
        output->device_local = owned_buffer.device_local;
        // Teardown invalidates every remaining lease before the device dies.
        // The scene-slot hold guarantees the last normal release is fence-safe.
        auto retirement = std::make_shared<NativeAlphaRetirement>();
        retirement->free = [this, owned = owned_buffer]() mutable {
            release_finished_buffer(owned);
        };
        // Native sorting can discard its last packet on the producer thread
        // while the render worker uses the allocation ledger. Enqueue without
        // allocating; only the renderer's serialized owner performs the free.
        std::function<void()> release = [queue = native_alpha_retirements_, retirement]() mutable {
            queue->enqueue(std::move(retirement));
        };
        native_alpha_retirement_records_.push_back(std::move(retirement));
        owned_buffer = {};
        output->release = std::move(release);
        native_alpha_outputs_.erase(
            std::remove_if(native_alpha_outputs_.begin(), native_alpha_outputs_.end(),
                           [](const auto &entry) { return entry.expired(); }),
            native_alpha_outputs_.end());
        native_alpha_outputs_.push_back(output);
        cleanup();
        return output;
    } catch (...) {
        cleanup();
        throw;
    }
}
// No Vulkan access, scene flush, submit or host wait on the producer thread.
static std::shared_ptr<NativeAlphaOutput>
queue_native_alpha_output(std::vector<std::uint32_t> words) {
    cc::geometry::alpha::profile::Scope timer(cc::geometry::alpha::profile::queue);
    cc::geometry::alpha::validate_words(words);
    auto output = std::make_shared<NativeAlphaOutput>();
    if (words[cc::geometry::alpha::version] != 5984)
        throw std::invalid_argument("Only raw native alpha packets can be queued");
    words.resize(cc::geometry::alpha::uploaded_words(words));
    output->input = std::move(words);
    return output;
}
std::array<std::uint64_t, 5> native_alpha_counters() const noexcept {
    return {native_alpha_fence_waits_.load(), native_alpha_host_readbacks_.load(),
            native_alpha_models_.load(), native_alpha_batches_.load(), native_alpha_scenes_.load()};
}
VkDescriptorSetLayout native_alpha_batch_set_layout_{};
VkPipelineLayout native_alpha_batch_layout_{};
std::array<VkPipeline, 4> native_alpha_batch_pipelines_{};
cc::geometry::alpha::BatchWork native_alpha_work_;
std::array<std::uint64_t, 4> native_alpha_pass_dispatches_{};
std::uint64_t native_alpha_lanes_used_{}, native_alpha_lanes_launched_{}, native_alpha_pass_barriers_{};
std::uint32_t native_alpha_max_groups_{};
std::uint64_t native_alpha_draw_commands_{}, native_alpha_draw_indices_{}, native_alpha_neighbor_edges_{};
std::array<std::uint64_t, 7> native_alpha_parallel_counters_for_test() const {
    return {native_alpha_pass_dispatches_[0], native_alpha_pass_dispatches_[1],
            native_alpha_pass_dispatches_[2], native_alpha_pass_dispatches_[3],
            native_alpha_lanes_used_, native_alpha_lanes_launched_, native_alpha_pass_barriers_};
}
std::shared_ptr<NativeAlphaArena> native_alpha_arena_;
std::vector<NativeAlphaOutput *> native_alpha_pending_;
std::vector<VkBufferCopy> native_alpha_upload_regions_;
VkDeviceSize native_alpha_upload_bytes_{};
std::uint64_t native_alpha_prepare_epoch_{};
unsigned native_alpha_scene_draws_{};
VkDeviceSize native_alpha_batch_bytes_{}, native_alpha_max_arena_bytes_{};
VkDeviceSize native_alpha_packet_bytes_{}, native_alpha_table_offset_{}, native_alpha_table_bytes_{};
VkDeviceSize native_alpha_storage_alignment_{1};
VkDeviceSize native_alpha_storage_limit_override_for_test_{};
void set_native_alpha_storage_limit_for_test(VkDeviceSize bytes) {
    native_alpha_storage_limit_override_for_test_ = bytes;
}
bool native_alpha_batch_fits(std::uint64_t packet_bytes, std::uint64_t table_bytes) const {
    const auto limit = native_alpha_storage_limit_override_for_test_
                           ? native_alpha_storage_limit_override_for_test_
                           : native_alpha_max_arena_bytes_;
    return packet_bytes <= limit && table_bytes <= limit;
}
std::uint64_t native_alpha_arena_allocations_{}, native_alpha_arena_reuses_{},
    native_alpha_arena_detaches_{}, native_alpha_batch_copies_{},
    native_alpha_upload_barriers_{}, native_alpha_dispatches_{}, native_alpha_arena_reclaims_{};
VkDeviceSize native_alpha_live_bytes_{}, native_alpha_peak_bytes_{};
std::array<std::uint64_t, 3> native_alpha_arena_memory() const {
    VkDeviceSize slots = native_alpha_arena_ ? native_alpha_arena_->allocated_bytes : 0;
    for (const auto &slot : spare_slots_)
        if (slot.native_alpha_arena)
            slots += slot.native_alpha_arena->allocated_bytes;
    return {native_alpha_live_bytes_, native_alpha_peak_bytes_, slots};
}
std::array<std::uint64_t, 7> native_alpha_arena_counters_for_test() const {
    return {native_alpha_arena_allocations_, native_alpha_arena_reuses_,
            native_alpha_arena_detaches_, native_alpha_batch_copies_,
            native_alpha_upload_barriers_, native_alpha_dispatches_, native_alpha_arena_reclaims_};
}
std::array<unsigned, 4> native_alpha_pipeline_creations_{};
std::array<unsigned, 4> native_alpha_pipeline_creations_for_test() const {
    return native_alpha_pipeline_creations_;
}
void ensure_native_alpha_batch_pipeline(bool diagnostic = false) {
    if (native_alpha_batch_pipelines_[2] && native_alpha_batch_pipelines_[3] &&
        (!diagnostic || (native_alpha_batch_pipelines_[0] && native_alpha_batch_pipelines_[1])))
        return;
    if (!native_alpha_available())
        throw std::runtime_error("Native alpha float controls unavailable for queued scene");
    VkPhysicalDeviceProperties properties{};
    f.vkGetPhysicalDeviceProperties(gpu, &properties);
    native_alpha_max_arena_bytes_ = properties.limits.maxStorageBufferRange;
    native_alpha_storage_alignment_ = properties.limits.minStorageBufferOffsetAlignment;
    native_alpha_max_groups_ = properties.limits.maxComputeWorkGroupCount[0];
    if (native_alpha_retirements_->closed)
        native_alpha_retirements_ = std::make_shared<NativeAlphaRetirementQueue>();
    const bool new_layout = !native_alpha_batch_layout_;
    std::array<bool, 4> created{};
    VkShaderModule module{};
    try {
        if (new_layout) {
            const std::array<VkDescriptorSetLayoutBinding, 2> bindings{{
                {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            }};
            VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            sl.bindingCount = unsigned(bindings.size());
            sl.pBindings = bindings.data();
            check(f.vkCreateDescriptorSetLayout(device, &sl, nullptr, &native_alpha_batch_set_layout_),
                  "native alpha batch set layout");
            VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pl.setLayoutCount = 1;
            pl.pSetLayouts = &native_alpha_batch_set_layout_;
            const VkPushConstantRange packet{VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
            pl.pushConstantRangeCount = 1;
            pl.pPushConstantRanges = &packet;
            check(f.vkCreatePipelineLayout(device, &pl, nullptr, &native_alpha_batch_layout_),
                  "native alpha batch layout");
        }
        const std::array<std::pair<const std::uint32_t *, std::size_t>, 4> shaders{{
            {native_alpha_init_comp_spv, sizeof(native_alpha_init_comp_spv)},
            {native_alpha_elements_comp_spv, sizeof(native_alpha_elements_comp_spv)},
            {native_alpha_small_comp_spv, sizeof(native_alpha_small_comp_spv)},
            {native_alpha_large_comp_spv, sizeof(native_alpha_large_comp_spv)},
        }};
        for (unsigned i = diagnostic ? 0 : 2; i < shaders.size(); ++i) {
            if (native_alpha_batch_pipelines_[i])
                continue;
            VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            sm.codeSize = shaders[i].second;
            sm.pCode = shaders[i].first;
            check(f.vkCreateShaderModule(device, &sm, nullptr, &module), "native alpha batch shader");
            VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            cp.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            cp.stage.module = module;
            cp.stage.pName = "main";
            cp.layout = native_alpha_batch_layout_;
            const auto injected = native_alpha_pipeline_failure_for_test.load();
            const auto result = injected != VK_SUCCESS ? injected :
                f.vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cp, nullptr,
                                          &native_alpha_batch_pipelines_[i]);
            f.vkDestroyShaderModule(device, module, nullptr);
            module = {};
            created[i] = native_alpha_batch_pipelines_[i] != VK_NULL_HANDLE;
            check(result, "native alpha batch pipeline");
            ++native_alpha_pipeline_creations_[i];
        }
    } catch (...) {
        if (module)
            f.vkDestroyShaderModule(device, module, nullptr);
        // A diagnostic failure cannot destroy production pipelines still used by a scene slot.
        for (unsigned i = 0; i < created.size(); ++i)
            if (created[i]) {
                f.vkDestroyPipeline(device, native_alpha_batch_pipelines_[i], nullptr);
                native_alpha_batch_pipelines_[i] = {};
            }
        if (new_layout) {
            if (native_alpha_batch_layout_)
                f.vkDestroyPipelineLayout(device, native_alpha_batch_layout_, nullptr);
            if (native_alpha_batch_set_layout_)
                f.vkDestroyDescriptorSetLayout(device, native_alpha_batch_set_layout_, nullptr);
            native_alpha_batch_layout_ = {};
            native_alpha_batch_set_layout_ = {};
        }
        throw;
    }
}

// Diagnostic timestamps are read only after the ordinary scene fence. Profiling
// disables overlap so this pool is never reset while a preceding scene uses it.
VkQueryPool native_alpha_queries_{};
unsigned native_alpha_query_capacity_{}, native_alpha_query_count_{};
float native_alpha_timestamp_period_{};
unsigned native_alpha_timestamp_bits_{};
std::uint64_t native_alpha_compute_ticks_{}, native_alpha_draw_ticks_{}, native_alpha_query_scenes_{};
std::array<std::uint64_t, 4> native_alpha_pass_ticks_{};
std::uint64_t native_alpha_last_profile_scene_{};
void collect_native_alpha_queries() {
    if (!native_alpha_query_count_)
        return;
    std::vector<std::uint64_t> values(native_alpha_query_count_);
    check(f.vkGetQueryPoolResults(device, native_alpha_queries_, 0, native_alpha_query_count_,
                                  values.size() * sizeof(values[0]), values.data(), sizeof(values[0]),
                                  VK_QUERY_RESULT_64_BIT), "completed alpha timestamps");
    const auto mask = native_alpha_timestamp_bits_ == 64 ? ~std::uint64_t{0} :
        (std::uint64_t{1} << native_alpha_timestamp_bits_) - 1;
    native_alpha_compute_ticks_ += (values[9] - values[0]) & mask;
    for (unsigned pass = 0; pass < native_alpha_pass_ticks_.size(); ++pass)
        native_alpha_pass_ticks_[pass] += (values[2 + 2 * pass] - values[1 + 2 * pass]) & mask;
    for (unsigned i = 10; i < values.size(); i += 2)
        native_alpha_draw_ticks_ += (values[i + 1] - values[i]) & mask;
    ++native_alpha_query_scenes_;
    native_alpha_query_count_ = 0;
}
void prepare_native_alpha_queries(unsigned alpha_draws) {
    if (!cc::geometry::alpha::profile::enabled())
        return;
    const unsigned needed = 10 + 2 * alpha_draws;
    if (needed <= native_alpha_query_capacity_)
        return;
    if (!native_alpha_timestamp_bits_) {
        VkPhysicalDeviceProperties properties{};
        f.vkGetPhysicalDeviceProperties(gpu, &properties);
        unsigned count{};
        f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
        std::vector<VkQueueFamilyProperties> queues(count);
        f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, queues.data());
        native_alpha_timestamp_period_ = properties.limits.timestampPeriod;
        native_alpha_timestamp_bits_ = queues.at(family).timestampValidBits;
        if (!native_alpha_timestamp_bits_ || native_alpha_timestamp_bits_ > 64 ||
            !(native_alpha_timestamp_period_ > 0))
            throw std::runtime_error("Alpha timestamp profiling unsupported");
    }
    if (native_alpha_queries_)
        f.vkDestroyQueryPool(device, native_alpha_queries_, nullptr);
    native_alpha_queries_ = {};
    VkQueryPoolCreateInfo query{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    query.queryType = VK_QUERY_TYPE_TIMESTAMP;
    query.queryCount = needed * 2;
    check(f.vkCreateQueryPool(device, &query, nullptr, &native_alpha_queries_), "alpha timestamps");
    native_alpha_query_capacity_ = query.queryCount;
}
void begin_native_alpha_queries() {
    if (!native_alpha_queries_)
        return;
    f.vkCmdResetQueryPool(cmd, native_alpha_queries_, 0, native_alpha_query_capacity_);
    f.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, native_alpha_queries_, 0);
    native_alpha_query_count_ = 1;
}
void stamp_native_alpha_query() {
    if (native_alpha_queries_) {
        if (native_alpha_query_count_ >= native_alpha_query_capacity_)
            throw std::runtime_error("Alpha timestamp capacity exhausted");
        f.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, native_alpha_queries_,
                              native_alpha_query_count_++);
    }
}
void report_native_alpha_profile(bool final = false) {
    if (!cc::geometry::alpha::profile::enabled())
        return;
    namespace p = cc::geometry::alpha::profile;
    native_alpha_last_profile_scene_ = native_alpha_scenes_.load();
    std::string stages;
    for (unsigned i = 0; i < p::count; ++i) {
        stages += " " + std::string(p::names[i]) + "_ns=" +
                  std::to_string(p::nanoseconds[i].load());
        stages += " " + std::string(p::names[i]) + "_calls=" +
                  std::to_string(p::calls[i].load());
    }
    constexpr const char *pass_names[] = {"init", "elements", "small", "large"};
    for (unsigned pass = 0; pass < native_alpha_pass_ticks_.size(); ++pass) {
        stages += " gpu_" + std::string(pass_names[pass]) + "_ms=" +
                  std::to_string(double(native_alpha_pass_ticks_[pass]) *
                                 native_alpha_timestamp_period_ / 1000000.);
        stages += " dispatch_" + std::string(pass_names[pass]) + "=" +
                  std::to_string(native_alpha_pass_dispatches_[pass]);
    }
    stages += " pass_barriers=" + std::to_string(native_alpha_pass_barriers_);
    stages += " lanes_used=" + std::to_string(native_alpha_lanes_used_);
    stages += " lanes_launched=" + std::to_string(native_alpha_lanes_launched_);
    stages += " draw_logical=" + std::to_string(draws);
    stages += " draw_gpu=" + std::to_string(submitted_draws);
    stages += " draw_combined=" + std::to_string(combined_draws);
    stages += " alpha_draw_commands=" + std::to_string(native_alpha_draw_commands_);
    stages += " alpha_draw_indices=" + std::to_string(native_alpha_draw_indices_);
    stages += " alpha_neighbor_edges=" + std::to_string(native_alpha_neighbor_edges_);

    // This opt-in sample is intentionally unthrottled. One call site inside a
    // per-stage MW3_LOG loop suppresses different stages before gameplay begins.
    sdlfe::log::line(sdlfe::log::Level::info,
        "[ALPHA_PROFILE] final=%u scenes=%llu presents=%llu gpu_scenes=%llu "
        "gpu_compute_ms=%.6f gpu_draw_ms=%.6f arena_allocations=%llu arena_reuses=%llu "
        "arena_detaches=%llu arena_reclaims=%llu batch_copies=%llu upload_barriers=%llu dispatches=%llu%s\n",
        unsigned(final), (unsigned long long)native_alpha_scenes_.load(),
        (unsigned long long)presents, (unsigned long long)native_alpha_query_scenes_,
        double(native_alpha_compute_ticks_) * native_alpha_timestamp_period_ / 1000000.,
        double(native_alpha_draw_ticks_) * native_alpha_timestamp_period_ / 1000000.,
        (unsigned long long)native_alpha_arena_allocations_,
        (unsigned long long)native_alpha_arena_reuses_,
        (unsigned long long)native_alpha_arena_detaches_,
        (unsigned long long)native_alpha_arena_reclaims_,
        (unsigned long long)native_alpha_batch_copies_,
        (unsigned long long)native_alpha_upload_barriers_,
        (unsigned long long)native_alpha_dispatches_, stages.c_str());
}
std::shared_ptr<NativeAlphaArena> make_native_alpha_arena(VkDeviceSize bytes) {
    cc::geometry::alpha::profile::Scope timer(cc::geometry::alpha::profile::arena_allocate);
    // Reserve all potentially throwing ownership bookkeeping before publication.
    native_alpha_retirement_records_.reserve(native_alpha_retirement_records_.size() + 1);
    auto arena = std::make_shared<NativeAlphaArena>();
    auto retirement = std::make_shared<NativeAlphaRetirement>();
    Buffer upload, storage;
    VkDescriptorPool pool{};
    try {
        ensure(upload, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        ensure_device_buffer(storage, bytes,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        if (!storage.device_local)
            throw std::runtime_error("Native alpha arena is not device local");
        // Buffer::memory_size describes pooled suballocations only. These
        // dedicated buffers keep it zero, so query their actual reserved ranges.
        VkMemoryRequirements upload_memory{}, storage_memory{};
        f.vkGetBufferMemoryRequirements(device, upload.buffer, &upload_memory);
        f.vkGetBufferMemoryRequirements(device, storage.buffer, &storage_memory);
        const VkDeviceSize allocated_bytes = upload_memory.size + storage_memory.size;
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = 1;
        pi.poolSizeCount = 1;
        pi.pPoolSizes = &size;
        check(f.vkCreateDescriptorPool(device, &pi, nullptr, &pool), "native alpha arena pool");
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &native_alpha_batch_set_layout_;
        check(f.vkAllocateDescriptorSets(device, &ai, &arena->compute_set), "native alpha arena set");
        // Both ranges are installed once per batch after the slot fence and
        // retained-lease check. One set survives every reuse of this generation.
        retirement->free = [this, upload, storage, pool, allocated_bytes]() mutable {
            ++native_alpha_arena_reclaims_;
            native_alpha_live_bytes_ -= allocated_bytes;
            f.vkDestroyDescriptorPool(device, pool, nullptr);
            release_finished_buffer(upload);
            release_finished_buffer(storage);
        };
        arena->release = [queue = native_alpha_retirements_, retirement]() mutable {
            queue->enqueue(std::move(retirement));
        };
        native_alpha_retirement_records_.push_back(retirement);
        arena->upload = upload.buffer;
        arena->buffer = storage.buffer;
        arena->mapped = upload.mapped;
        arena->capacity = bytes;
        arena->allocated_bytes = allocated_bytes;
        native_alpha_live_bytes_ += arena->allocated_bytes;
        native_alpha_peak_bytes_ = std::max(native_alpha_peak_bytes_, native_alpha_live_bytes_);
        ++native_alpha_arena_allocations_;
        return arena;
    } catch (...) {
        if (pool)
            f.vkDestroyDescriptorPool(device, pool, nullptr);
        release_finished_buffer(upload);
        release_finished_buffer(storage);
        throw;
    }
}
void prepare_native_alpha_batch(const Scene &scene) {
    cc::geometry::alpha::profile::Scope timer(cc::geometry::alpha::profile::prepare);
    struct Scope {
        bool &active;
        explicit Scope(bool &value) : active(value) { active = true; }
        ~Scope() { active = false; }
    } scope(native_alpha_recording_);
    native_alpha_pending_.clear();
    native_alpha_batch_bytes_ = 0;
    native_alpha_upload_regions_.clear();
    native_alpha_upload_bytes_ = 0;
    native_alpha_scene_draws_ = 0;
    if (++native_alpha_prepare_epoch_ == 0)
        throw std::overflow_error("Native alpha preparation epoch exhausted");
    for (const auto &draw : scene.draws) {
        if (!draw.native_alpha)
            continue;
        ++native_alpha_scene_draws_;
        auto *output = const_cast<NativeAlphaOutput *>(draw.native_alpha.get());
        if (output->buffer ||
            (output->prepare_owner == this && output->prepare_epoch == native_alpha_prepare_epoch_))
            continue;
        native_alpha_pending_.push_back(output);
        native_alpha_outputs_.push_back(
            std::const_pointer_cast<NativeAlphaOutput>(draw.native_alpha));
        output->prepare_owner = this;
        output->prepare_epoch = native_alpha_prepare_epoch_;
    }
    if (native_alpha_scene_draws_)
        ensure_native_alpha_draw_modules();
    // First appearance fixes arena offsets independently of host allocation
    // addresses. Neither packet deduplication nor dispatch changes draw order.
    if (native_alpha_pending_.empty())
        return;
    if (scene_pending)
        throw std::runtime_error("Native alpha arena selected before its scene fence completed");
    ensure_native_alpha_batch_pipeline();
    {
    cc::geometry::alpha::profile::Scope table_timer(cc::geometry::alpha::profile::table_build);
    native_alpha_work_.clear();
    for (auto *output : native_alpha_pending_) {
        require_native_hypot_diagnostic_contract(output->input);
        const VkDeviceSize bytes =
            cc::geometry::alpha::packet_words(output->input) * sizeof(std::uint32_t);
        if (bytes > native_alpha_max_arena_bytes_ - native_alpha_batch_bytes_)
            throw std::length_error("Native alpha batch exceeds storage buffer range");
        output->buffer_offset = native_alpha_batch_bytes_;
        output->input_upload_offset = native_alpha_upload_bytes_;
        const auto input_bytes = VkDeviceSize(output->input.size()) * sizeof(std::uint32_t);
        native_alpha_upload_regions_.push_back(
            {native_alpha_upload_bytes_, native_alpha_batch_bytes_, input_bytes});
        native_alpha_upload_bytes_ += input_bytes;
        native_alpha_work_.append(output->input, std::uint32_t(native_alpha_batch_bytes_ / 4));
        native_alpha_batch_bytes_ += bytes;
    }
    if (!native_alpha_work_.passes[0].empty() || !native_alpha_work_.passes[1].empty())
        ensure_native_alpha_batch_pipeline(true);
    native_alpha_packet_bytes_ = native_alpha_batch_bytes_;
    native_alpha_table_bytes_ = native_alpha_work_.layout(0) * 4;
    if (native_alpha_table_bytes_ > native_alpha_max_arena_bytes_)
        throw std::length_error("Native alpha work view exceeds storage buffer range");
    native_alpha_table_offset_ =
        (native_alpha_packet_bytes_ + native_alpha_storage_alignment_ - 1) /
        native_alpha_storage_alignment_ * native_alpha_storage_alignment_;
    native_alpha_batch_bytes_ = native_alpha_table_offset_ + native_alpha_table_bytes_;
    native_alpha_upload_regions_.push_back(
        {native_alpha_upload_bytes_, native_alpha_table_offset_, native_alpha_table_bytes_});
    }
    // A completed fence releases the slot's GPU holds. An external packet can
    // still outlive that fence, so retained generations must be detached too.
    const bool leased = native_alpha_arena_ && native_alpha_arena_.use_count() != 1;
    if (!native_alpha_arena_ || leased || native_alpha_arena_->capacity < native_alpha_batch_bytes_) {
        const VkDeviceSize previous = native_alpha_arena_ ? native_alpha_arena_->capacity : 0;
        const auto capacity = native_alpha_batch_bytes_ > previous
            ? std::min(2 * native_alpha_max_arena_bytes_ + native_alpha_storage_alignment_,
                std::max(native_alpha_batch_bytes_,
                         mw34::allocation::stream_capacity(previous + previous / 2)))
            : previous;
        auto replacement = make_native_alpha_arena(capacity);
        native_alpha_arena_detaches_ += leased;
        native_alpha_arena_ = std::move(replacement);
    } else {
        ++native_alpha_arena_reuses_;
    }
    const std::array<VkDescriptorBufferInfo, 2> ranges{{
        {native_alpha_arena_->buffer, 0, native_alpha_packet_bytes_},
        {native_alpha_arena_->buffer, native_alpha_table_offset_, native_alpha_table_bytes_},
    }};
    std::array<VkWriteDescriptorSet, 2> writes{};
    for (unsigned binding = 0; binding < writes.size(); ++binding) {
        writes[binding] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[binding].dstSet = native_alpha_arena_->compute_set;
        writes[binding].dstBinding = binding;
        writes[binding].descriptorCount = 1;
        writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[binding].pBufferInfo = &ranges[binding];
    }
    f.vkUpdateDescriptorSets(device, unsigned(writes.size()), writes.data(), 0, nullptr);
    const bool profiling_enabled = cc::geometry::alpha::profile::enabled();
    for (auto *output : native_alpha_pending_) {
        cc::geometry::alpha::profile::Scope upload_timer(cc::geometry::alpha::profile::upload, true,
                                                         profiling_enabled);
        const VkDeviceSize input_bytes = output->input.size() * sizeof(std::uint32_t);
        std::memcpy(static_cast<std::byte *>(native_alpha_arena_->mapped) +
                        output->input_upload_offset,
                    output->input.data(), std::size_t(input_bytes));
        output->arena = native_alpha_arena_;
        output->buffer = native_alpha_arena_->buffer;
        output->upload = native_alpha_arena_->upload;
        output->compute_set = native_alpha_arena_->compute_set;
        output->size = cc::geometry::alpha::packet_words(output->input) * sizeof(std::uint32_t);
        output->device_local = true;
    }
    for (unsigned pass = 0; pass < native_alpha_work_.passes.size(); ++pass) {
        const auto &work = native_alpha_work_.passes[pass];
        if (!work.empty()) {
            cc::geometry::alpha::profile::Scope upload_timer(cc::geometry::alpha::profile::upload,
                                                             true, profiling_enabled);
            std::memcpy(static_cast<std::byte *>(native_alpha_arena_->mapped) +
                            native_alpha_upload_bytes_ +
                            VkDeviceSize(native_alpha_work_.offsets[pass]) * 4,
                        work.data(), work.size() * sizeof(work[0]));
        }
    }
}

void record_native_alpha_batch(const Scene &) {
    cc::geometry::alpha::profile::Scope timer(cc::geometry::alpha::profile::record);
    if (native_alpha_pending_.empty()) {
        for (unsigned i = 0; i < 8; ++i)
            stamp_native_alpha_query();
        return;
    }
    struct Scope {
        bool &active;
        explicit Scope(bool &value) : active(value) { active = true; }
        ~Scope() { active = false; }
    } scope(native_alpha_recording_);
    // One transfer call with disjoint input regions; no GPU-only output or
    // record scratch crosses either upload copy, even on a reused generation.
    f.vkCmdCopyBuffer(cmd, native_alpha_arena_->upload, native_alpha_arena_->buffer,
                      unsigned(native_alpha_upload_regions_.size()),
                      native_alpha_upload_regions_.data());
    ++native_alpha_batch_copies_;
    VkMemoryBarrier uploaded{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    uploaded.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    uploaded.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           0, 1, &uploaded, 0, nullptr, 0, nullptr);
    ++native_alpha_upload_barriers_;
    f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, native_alpha_batch_layout_,
                              0, 1, &native_alpha_arena_->compute_set, 0, nullptr);
    for (unsigned pass = 0; pass < native_alpha_work_.passes.size(); ++pass) {
        stamp_native_alpha_query();
        const auto count = std::uint32_t(native_alpha_work_.passes[pass].size());
        if (count) {
            const std::array<std::uint32_t, 2> parameters{native_alpha_work_.offsets[pass], count};
            f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, native_alpha_batch_pipelines_[pass]);
            f.vkCmdPushConstants(cmd, native_alpha_batch_layout_, VK_SHADER_STAGE_COMPUTE_BIT,
                                  0, sizeof(parameters), parameters.data());
            const auto groups = (count + 31u) / 32u;
            const auto rows = (groups - 1u) / native_alpha_max_groups_ + 1u;
            const auto columns = (groups - 1u) / rows + 1u;
            f.vkCmdDispatch(cmd, columns, rows, 1);
            ++native_alpha_dispatches_;
            ++native_alpha_pass_dispatches_[pass];
            native_alpha_lanes_used_ += count;
            native_alpha_lanes_launched_ += std::uint64_t(columns) * rows * 32;
        }
        stamp_native_alpha_query();
        // Init and the element reduction are producers for later passes. The
        // two polygon tables have disjoint ranges and need no barrier between.
        if (pass < 2 && count) {
            VkMemoryBarrier prepared{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            prepared.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            prepared.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            ++native_alpha_pass_barriers_;
            f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &prepared,
                                   0, nullptr, 0, nullptr);
        }
    }
    native_alpha_models_ += native_alpha_pending_.size();
    VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    ready.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    ready.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
    f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 1, &ready, 0, nullptr, 0, nullptr);
    native_alpha_pending_.clear();
    ++native_alpha_batches_;
}
// Explicit offline readback witness. It executes the same work-table builder,
// arena, pipelines and recording path as production, then reads the completed
// batch only for comparison with the serial state oracle.
bool compute_native_alpha_parallel_for_test(std::vector<std::vector<std::uint32_t>> &models,
                                            bool dirty_arena = false) {
    namespace abi = cc::geometry::alpha;
    if (abi::profile::enabled())
        throw std::logic_error("Parallel oracle requires profiling off");
    settle();
    if (!device)
        init();
    if (!native_alpha_available())
        return false;
    Scene scene;
    std::vector<std::shared_ptr<NativeAlphaOutput>> outputs;
    for (const auto &words : models) {
        auto output = queue_native_alpha_output(words);
        Draw draw{};
        draw.native_alpha = output;
        scene.draws.push_back(std::move(draw));
        outputs.push_back(std::move(output));
    }
    if (outputs.empty())
        throw std::invalid_argument("Parallel oracle needs at least one model");
    prepare_native_alpha_batch(scene);
    Buffer readback, poison;
    try {
        ensure(readback, native_alpha_batch_bytes_, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        check(f.vkResetCommandPool(device, commandPool, 0), "reset parallel alpha oracle");
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        trace::VkFrameTrace::ScopedRecord aux_trace(vk_trace_, trace::Stream::Scene,
                                                    trace::SubmissionKind::AuxSkinProbe);
        check(f.vkBeginCommandBuffer(cmd, &begin), "begin parallel alpha oracle");
        aux_trace.on_cmd_began(cmd);
        if (dirty_arena) {
            ensure(poison, native_alpha_batch_bytes_, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            std::memset(poison.mapped, 0xa5, std::size_t(native_alpha_batch_bytes_));
            const VkBufferCopy dirty{0, 0, native_alpha_batch_bytes_};
            f.vkCmdCopyBuffer(cmd, poison.buffer, native_alpha_arena_->buffer, 1, &dirty);
            VkMemoryBarrier filled{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            filled.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            filled.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &filled, 0, nullptr, 0,
                                   nullptr);
        }
        record_native_alpha_batch(scene);
        VkMemoryBarrier transfer{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        transfer.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        transfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &transfer, 0, nullptr, 0, nullptr);
        const VkBufferCopy copy{0, 0, native_alpha_batch_bytes_};
        f.vkCmdCopyBuffer(cmd, native_alpha_arena_->buffer, readback.buffer, 1, &copy);
        transfer.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        transfer.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &transfer, 0, nullptr, 0, nullptr);
        aux_trace.on_before_cmd_end(cmd);
        const auto ended = f.vkEndCommandBuffer(cmd);
        aux_trace.on_cmd_ended(ended);
        check(ended, "end parallel alpha oracle");
        check(f.vkResetFences(device, 1, &fence), "reset parallel alpha oracle fence");
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        check(aux_trace.submit([&] { return f.vkQueueSubmit(queue, 1, &submit, fence); }),
              "submit parallel alpha oracle");
        scene_pending = true;
        settle();
        bool accepted = true;
        for (unsigned i = 0; i < outputs.size(); ++i) {
            models[i].resize(abi::packet_words(models[i]));
            std::memcpy(models[i].data(),
                        static_cast<const std::byte *>(readback.mapped) + outputs[i]->buffer_offset,
                        models[i].size() * sizeof(std::uint32_t));
            accepted = accepted && models[i][abi::status] == 0;
        }
        release_finished_buffer(readback);
        release_finished_buffer(poison);
        return accepted;
    } catch (...) {
        // If a submit succeeded, the ordinary fence must retire the diagnostic
        // transfer before its host-visible buffer is released.
        settle();
        release_finished_buffer(readback);
        release_finished_buffer(poison);
        throw;
    }
}
static void compare_native_alpha_draw_words(const std::vector<std::uint32_t> &source,
                                            const std::vector<std::uint32_t> &serial,
                                            const std::vector<std::uint32_t> &parallel) {
    namespace abi = cc::geometry::alpha;
    const auto equal = [&](unsigned at, std::size_t count) {
        if (!std::equal(serial.begin() + at, serial.begin() + at + count, parallel.begin() + at))
            throw std::runtime_error("Parallel alpha differs from serial consumed words at " +
                                     std::to_string(at));
    };
    for (auto header : {abi::needs, abi::fog_any, abi::fog_computed, abi::clip3d_used})
        equal(header, 1);
    const auto work = source[abi::record_offset];
    if (!source[abi::total_words] &&
        !std::equal(source.begin() + work, source.begin() + work + abi::capacity * 8,
                    parallel.begin() + work))
        throw std::runtime_error("Parallel polygons wrote shared native work slots");
    for (unsigned polygon = 0; polygon < source[abi::polygons]; ++polygon) {
        const auto at = source[abi::polygon_offset] + abi::polygon_words * polygon;
        equal(at + abi::output_count, 4);
        const auto count = serial[at + abi::output_count];
        equal(source[at + abi::output], count * 8);
        if (source[abi::stateful] && count >= 3)
            equal(source[at + abi::output_indices], (count - 2) * 3);
        if (source[abi::refresh_cache])
            equal(source[at + abi::baked], source[at + abi::flags] & 255u);
    }
}
bool compute_native_alpha(std::vector<std::uint32_t> &words) {
    const auto source = words;
    const bool accepted = bool(compute_native_alpha_output(words, false));
    if (source[0] == 5984) {
        std::vector<std::vector<std::uint32_t>> parallel{source};
        const bool parallel_accepted = compute_native_alpha_parallel_for_test(parallel);
        if (accepted != parallel_accepted)
            throw std::runtime_error("Parallel alpha changed a serial arithmetic refusal");
        if (accepted)
            compare_native_alpha_draw_words(source, words, parallel.front());
    }
    return accepted;
}

void destroy_native_alpha_outputs() noexcept {
    collect_native_alpha_queries();
    report_native_alpha_profile(true);
    if (native_alpha_queries_)
        f.vkDestroyQueryPool(device, native_alpha_queries_, nullptr);
    native_alpha_queries_ = {};
    native_alpha_query_capacity_ = 0;
    native_alpha_ready_.store(false);
    for (auto pipeline : native_alpha_batch_pipelines_)
        if (pipeline)
            f.vkDestroyPipeline(device, pipeline, nullptr);
    if (native_alpha_batch_layout_)
        f.vkDestroyPipelineLayout(device, native_alpha_batch_layout_, nullptr);
    if (native_alpha_batch_set_layout_)
        f.vkDestroyDescriptorSetLayout(device, native_alpha_batch_set_layout_, nullptr);
    native_alpha_batch_pipelines_ = {};
    native_alpha_batch_layout_ = {};
    native_alpha_batch_set_layout_ = {};
    for (auto &entry : native_alpha_outputs_)
        if (auto output = entry.lock())
            output->reset();
    native_alpha_outputs_.clear();
    native_alpha_inflight_.clear();
    native_alpha_pending_.clear();
    native_alpha_arena_.reset();
    {
        std::lock_guard lock(native_alpha_retirements_->mutex);
        native_alpha_retirements_->closed = true;
        native_alpha_retirements_->head.reset();
    }
    for (const auto &item : native_alpha_retirement_records_) {
        item->next.reset();
        auto free = std::move(item->free);
        item->free = {};
        if (free)
            free();
    }
    native_alpha_retirement_records_.clear();
}
