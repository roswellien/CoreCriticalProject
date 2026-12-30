// GPU float readback for the mixed-bone contract. The compute entry shares
// skinVertex with native_geometry.vert; production draws still skin in VS.
std::vector<std::array<float, 6>> probe_prepared_skinning(
    const ModelGeometry &geometry, const std::vector<mw34::skinning::Bone> &bones) {
  if (geometry.vertices.empty() || geometry.vertices.size() > 65535 || bones.empty() ||
      geometry.bone_indices.size() != geometry.vertices.size())
    throw std::runtime_error("Skinning probe input size mismatch");
  for (const auto index : geometry.bone_indices)
    if (index >= bones.size())
      throw std::runtime_error("Skinning probe index outside palette");
  settle();
  if (!device)
    init();
  Buffer input, palette, output;
  VkDescriptorSetLayout set_layout{};
  VkPipelineLayout layout{};
  VkPipeline pipeline{};
  VkShaderModule module{};
  VkDescriptorPool pool{};
  auto cleanup = [&] {
    if (pool) f.vkDestroyDescriptorPool(device, pool, nullptr);
    if (pipeline) f.vkDestroyPipeline(device, pipeline, nullptr);
    if (module) f.vkDestroyShaderModule(device, module, nullptr);
    if (layout) f.vkDestroyPipelineLayout(device, layout, nullptr);
    if (set_layout) f.vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
    destroy_buffer(input);
    destroy_buffer(palette);
    destroy_buffer(output);
  };
  try {
    const auto count = std::uint32_t(geometry.vertices.size());
    const auto vertex_bytes = count * sizeof(ModelVertex);
    ensure(input, vertex_bytes + count * sizeof(std::uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    std::memcpy(input.mapped, geometry.vertices.data(), vertex_bytes);
    std::memcpy(static_cast<unsigned char *>(input.mapped) + vertex_bytes,
                geometry.bone_indices.data(), count * sizeof(std::uint32_t));
    ensure(palette, bones.size() * sizeof(mw34::skinning::Bone),
           VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    std::memcpy(palette.mapped, bones.data(), bones.size() * sizeof(mw34::skinning::Bone));
    ensure(output, count * sizeof(std::array<float, 6>), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
    std::array<VkDescriptorSetLayoutBinding, 3> bindings{};
    for (unsigned i = 0; i < bindings.size(); ++i)
      bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = unsigned(bindings.size());
    sl.pBindings = bindings.data();
    check(f.vkCreateDescriptorSetLayout(device, &sl, nullptr, &set_layout),
          "skin probe set layout");
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof count};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &set_layout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push;
    check(f.vkCreatePipelineLayout(device, &pl, nullptr, &layout), "skin probe layout");
    VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    sm.codeSize = sizeof(prepared_skinning_check_comp_spv);
    sm.pCode = prepared_skinning_check_comp_spv;
    check(f.vkCreateShaderModule(device, &sm, nullptr, &module), "skin probe shader");
    VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cp.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cp.stage.module = module;
    cp.stage.pName = "main";
    cp.layout = layout;
    check(f.vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cp, nullptr, &pipeline),
          "skin probe pipeline");
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &size;
    check(f.vkCreateDescriptorPool(device, &pi, nullptr, &pool), "skin probe pool");
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &set_layout;
    VkDescriptorSet set{};
    check(f.vkAllocateDescriptorSets(device, &ai, &set), "skin probe set");
    const std::array<VkDescriptorBufferInfo, 3> info{{
        {input.buffer, 0, input.size}, {palette.buffer, 0, palette.size},
        {output.buffer, 0, output.size}}};
    std::array<VkWriteDescriptorSet, 3> writes{};
    for (unsigned i = 0; i < writes.size(); ++i) {
      writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
      writes[i].dstSet = set;
      writes[i].dstBinding = i;
      writes[i].descriptorCount = 1;
      writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[i].pBufferInfo = &info[i];
    }
    f.vkUpdateDescriptorSets(device, unsigned(writes.size()), writes.data(), 0, nullptr);
    check(f.vkResetCommandPool(device, commandPool, 0), "reset skin probe");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    trace::VkFrameTrace::ScopedRecord aux_trace(
        vk_trace_, trace::Stream::Scene, trace::SubmissionKind::AuxSkinProbe);
    check(f.vkBeginCommandBuffer(cmd, &begin), "begin skin probe");
    aux_trace.on_cmd_began(cmd);
    f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
    f.vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof count, &count);
    f.vkCmdDispatch(cmd, count, 1, 1);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                          0, 1, &barrier, 0, nullptr, 0, nullptr);
    aux_trace.on_before_cmd_end(cmd);
    const VkResult aux_end_r = f.vkEndCommandBuffer(cmd);
    aux_trace.on_cmd_ended(aux_end_r);
    check(aux_end_r, "end skin probe");
    check(f.vkResetFences(device, 1, &fence), "reset skin probe fence");
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    check(aux_trace.submit([&] { return f.vkQueueSubmit(queue, 1, &submit, fence); }),
          "submit skin probe");
    scene_pending = true;
    settle();
    std::vector<std::array<float, 6>> result(count);
    std::memcpy(result.data(), output.mapped, result.size() * sizeof(result[0]));
    cleanup();
    return result;
  } catch (...) {
    cleanup();
    throw;
  }
}
