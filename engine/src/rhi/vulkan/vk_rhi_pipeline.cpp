#include "vk_rhi.hpp"

#include "../rhi_log.hpp"

namespace mosaic::rhi::detail {
namespace {
VkShaderStageFlagBits ToVkShaderStage(ShaderStage stage) noexcept {
  switch (stage) {
  case ShaderStage::Vertex:
    return VK_SHADER_STAGE_VERTEX_BIT;
  case ShaderStage::Hull:
    return VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
  case ShaderStage::Domain:
    return VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
  case ShaderStage::Fragment:
    return VK_SHADER_STAGE_FRAGMENT_BIT;
  case ShaderStage::Compute:
    return VK_SHADER_STAGE_COMPUTE_BIT;
  }
  return VK_SHADER_STAGE_VERTEX_BIT;
}
VkStencilOpState Stencil(const DepthStencilState::StencilOpDesc &state,
                         const DepthStencilState &config) {
  return {ToVkStencilOp(state.fail_op),
          ToVkStencilOp(state.pass_op),
          ToVkStencilOp(state.depth_fail_op),
          ToVkCompareOp(state.func),
          config.stencil_read_mask,
          config.stencil_write_mask,
          0};
}
VkPipelineColorBlendAttachmentState Blend(const BlendState::RenderTargetBlend &state) {
  return {state.blend_enable,
          ToVkBlendFactor(state.src_blend),
          ToVkBlendFactor(state.dst_blend),
          ToVkBlendOp(state.blend_op),
          ToVkBlendFactor(state.src_blend_alpha),
          ToVkBlendFactor(state.dst_blend_alpha),
          ToVkBlendOp(state.blend_op_alpha),
          state.render_target_write_mask};
}
struct SpecializationStorage {
  std::vector<VkSpecializationMapEntry> map;
  std::vector<u32> data;
  VkSpecializationInfo info{};

  const VkSpecializationInfo *Build(std::span<const SpecializationEntry> entries) {
    if (entries.empty())
      return nullptr;
    map.reserve(entries.size());
    data.reserve(entries.size());
    for (size_t i = 0; i < entries.size(); ++i) {
      map.push_back({entries[i].constant_id, static_cast<u32>(i * sizeof(u32)), sizeof(u32)});
      data.push_back(entries[i].value);
    }
    info.mapEntryCount = static_cast<u32>(map.size());
    info.pMapEntries = map.data();
    info.dataSize = data.size() * sizeof(u32);
    info.pData = data.data();
    return &info;
  }
};
} /* namespace */

VoidResult VulkanBackend::Create(VulkanObject &object, const ComputePipelineDesc &desc,
                                 std::span<NativeObject *const> dependencies) {
  const std::string entry(desc.entry);
  SpecializationStorage spec;
  VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  pipeline.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                    nullptr,
                    0,
                    ToVkShaderStage(ShaderStage::Compute),
                    static_cast<VulkanObject *>(dependencies[0])->shader,
                    entry.c_str(),
                    spec.Build(desc.specialization)};
  pipeline.layout = layout;
  pipeline.basePipelineHandle = VK_NULL_HANDLE;
  pipeline.basePipelineIndex = -1;
  object.pipeline = VK_NULL_HANDLE;

  VkResult res =
      vkCreateComputePipelines(device, pipeline_cache, 1, &pipeline, nullptr, &object.pipeline);
  if ((res != VK_SUCCESS || object.pipeline == VK_NULL_HANDLE) &&
      pipeline_cache != VK_NULL_HANDLE) {
    MOSAIC_LOG_WARN(logcat::LogRhi,
                    "Creating compute pipeline '{}' from the pipeline cache returned {} with a {} "
                    "handle; retrying without the cache",
                    entry, VkResultName(res), object.pipeline == VK_NULL_HANDLE ? "null" : "valid");
    object.pipeline = VK_NULL_HANDLE;
    res = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &object.pipeline);
  }
  if (res != VK_SUCCESS)
    return VkStatus(res, "Create Vulkan compute pipeline");
  if (object.pipeline == VK_NULL_HANDLE)
    return Failure("Create Vulkan compute pipeline '" + std::string(entry) +
                   "' returned VK_SUCCESS with a null handle");
  if (!desc.debug_name.empty()) {
    SetDebugObjectName(VK_OBJECT_TYPE_PIPELINE, VkHandleToU64(object.pipeline), desc.debug_name);
  }
  NotePipelineCompiled();
  return {};
}

VoidResult VulkanBackend::Create(VulkanObject &object, const GraphicsPipelineDesc &desc,
                                 std::span<NativeObject *const> dependencies) {
  const auto &limits = properties.limits;
  const auto &rasterizer = desc.rasterizer;
  const bool tess_requested = desc.topology == PrimitiveTopology::PATCHLIST ||
                              static_cast<bool>(desc.hull) || static_cast<bool>(desc.domain) ||
                              desc.patch_control_points > 0u;
  if (tess_requested &&
      (!caps.tessellation_shader || desc.topology != PrimitiveTopology::PATCHLIST || !desc.hull ||
       !desc.domain || desc.patch_control_points < 1u ||
       desc.patch_control_points > limits.maxTessellationPatchSize))
    return Invalid("Invalid Vulkan tessellation pipeline state");
  if ((rasterizer.fill_mode != FillMode::SOLID && !fill_non_solid) ||
      (!rasterizer.depth_clip_enable && !depth_clamp) ||
      (rasterizer.depth_bias_clamp != 0.0f && !depth_bias_clamp) ||
      (desc.blend.independent_blend_enable && !independent_blend) ||
      rasterizer.conservative_raster || rasterizer.antialiased_line_enable ||
      desc.topology >= PrimitiveTopology::COUNT ||
      desc.color_formats.size() > limits.maxColorAttachments)
    return Invalid("Unsupported Vulkan graphics pipeline state");

  const std::string vertex(desc.vertex_entry);
  const std::string fragment(desc.fragment_entry);
  const std::string hull(desc.hull_entry);
  const std::string domain(desc.domain_entry);
  SpecializationStorage vspec, fspec;
  std::array<VkPipelineShaderStageCreateInfo, 4> stages{};
  u32 stage_count = 0;
  size_t dep_index = 0;
  stages[stage_count++] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                           nullptr,
                           0,
                           ToVkShaderStage(ShaderStage::Vertex),
                           static_cast<VulkanObject *>(dependencies[dep_index++])->shader,
                           vertex.c_str(),
                           vspec.Build(desc.vertex_specialization)};
  if (desc.fragment)
    stages[stage_count++] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                             nullptr,
                             0,
                             ToVkShaderStage(ShaderStage::Fragment),
                             static_cast<VulkanObject *>(dependencies[dep_index++])->shader,
                             fragment.c_str(),
                             fspec.Build(desc.fragment_specialization)};
  if (tess_requested) {
    stages[stage_count++] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                             nullptr,
                             0,
                             ToVkShaderStage(ShaderStage::Hull),
                             static_cast<VulkanObject *>(dependencies[dep_index++])->shader,
                             hull.c_str(),
                             nullptr};
    stages[stage_count++] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                             nullptr,
                             0,
                             ToVkShaderStage(ShaderStage::Domain),
                             static_cast<VulkanObject *>(dependencies[dep_index++])->shader,
                             domain.c_str(),
                             nullptr};
  }
  std::array<VkFormat, 8> formats{};
  std::array<VkPipelineColorBlendAttachmentState, 8> blend_attachments{};
  for (size_t i = 0; i < desc.color_formats.size(); ++i) {
    formats[i] = ToVkFormat(desc.color_formats[i]);
    if (formats[i] == VK_FORMAT_UNDEFINED || IsDepthFormat(desc.color_formats[i]))
      return Invalid("Invalid color attachment pipeline format");
    blend_attachments[i] =
        Blend(desc.blend.render_target[desc.blend.independent_blend_enable ? i : 0]);
  }
  const auto depth = ToVkFormat(desc.depth_format);
  const bool stencil = Has(Aspects(desc.depth_format), ImageAspect::Stencil);
  if ((desc.depth_format != Format::UNKNOWN && !IsDepthFormat(desc.depth_format)) ||
      (desc.depth_stencil.depth_enable && depth == VK_FORMAT_UNDEFINED) ||
      (desc.depth_stencil.stencil_enable && !stencil))
    return Invalid("Invalid depth/stencil pipeline format");

  std::vector<VkVertexInputBindingDescription> vertex_bindings;
  std::vector<VkVertexInputAttributeDescription> attributes;
  const auto input_elements = desc.input_layout.Elements();
  if (input_elements.size() > limits.maxVertexInputAttributes)
    return Invalid("Too many Vulkan vertex attributes");
  std::vector<u32> next_offset(limits.maxVertexInputBindings);
  for (const auto &element : input_elements) {
    const auto slot = element.input_slot;
    const auto format = ToVkFormat(element.format);
    if (slot >= limits.maxVertexInputBindings || element.instance_step_rate > 1 ||
        format == VK_FORMAT_UNDEFINED || IsCompressedFormat(element.format) ||
        IsDepthFormat(element.format))
      return Invalid("Invalid vertex attribute layout");
    const auto rate = element.classification == InputClassification::PER_INSTANCE
                          ? VK_VERTEX_INPUT_RATE_INSTANCE
                          : VK_VERTEX_INPUT_RATE_VERTEX;
    const auto binding =
        std::ranges::find(vertex_bindings, slot, &VkVertexInputBindingDescription::binding);
    if (binding == vertex_bindings.end())
      vertex_bindings.push_back({slot, 0, rate});
    else if (binding->inputRate != rate)
      return Invalid("Vertex binding mixes input rates");
    const u32 offset =
        element.aligned_offset == U32_MAX ? next_offset[slot] : element.aligned_offset;
    const auto size = FormatBlockSize(element.format);
    if (offset > limits.maxVertexInputAttributeOffset || size > U32_MAX - offset)
      return Invalid("Vertex attribute offset exceeds Vulkan limits");
    next_offset[slot] = std::max(next_offset[slot], offset + size);
    attributes.push_back({static_cast<u32>(attributes.size()), slot, format, offset});
  }
  for (auto &binding : vertex_bindings) {
    const u32 stride = binding.binding < desc.vertex_binding_strides.size()
                           ? desc.vertex_binding_strides[binding.binding]
                           : 0;
    binding.stride = stride                     ? stride
                     : desc.input_layout.stride ? desc.input_layout.stride
                                                : next_offset[binding.binding];
    if (binding.stride > limits.maxVertexInputBindingStride ||
        binding.stride < next_offset[binding.binding])
      return Invalid("Vertex binding stride is incompatible with its attributes");
  }

  VkPipelineVertexInputStateCreateInfo vertex_input{
      VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  vertex_input.vertexBindingDescriptionCount = static_cast<u32>(vertex_bindings.size());
  vertex_input.pVertexBindingDescriptions = vertex_bindings.data();
  vertex_input.vertexAttributeDescriptionCount = static_cast<u32>(attributes.size());
  vertex_input.pVertexAttributeDescriptions = attributes.data();
  VkPipelineInputAssemblyStateCreateInfo assembly{
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  assembly.topology = ToVkTopology(desc.topology);
  VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport.viewportCount = viewport.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo raster{
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  raster.depthClampEnable = !rasterizer.depth_clip_enable;
  raster.polygonMode = ToVkFillMode(rasterizer.fill_mode);
  raster.cullMode = ToVkCullMode(rasterizer.cull_mode);
  raster.frontFace = desc.front_face == FrontFace::Clockwise ? VK_FRONT_FACE_CLOCKWISE
                                                             : VK_FRONT_FACE_COUNTER_CLOCKWISE;
  raster.depthBiasEnable = rasterizer.depth_bias || rasterizer.slope_scaled_depth_bias != 0;
  raster.depthBiasConstantFactor = static_cast<f32>(rasterizer.depth_bias);
  raster.depthBiasClamp = rasterizer.depth_bias_clamp;
  raster.depthBiasSlopeFactor = rasterizer.slope_scaled_depth_bias;
  raster.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo samples{
      VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  samples.rasterizationSamples = static_cast<VkSampleCountFlagBits>(desc.samples);
  samples.alphaToCoverageEnable = desc.blend.alpha_to_coverage_enable;
  VkPipelineDepthStencilStateCreateInfo depth_state{
      VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  depth_state.depthTestEnable = desc.depth_stencil.depth_enable;
  depth_state.depthWriteEnable =
      desc.depth_stencil.depth_enable && desc.depth_stencil.depth_write_mask;
  depth_state.depthCompareOp = ToVkCompareOp(desc.depth_stencil.depth_func);
  depth_state.stencilTestEnable = desc.depth_stencil.stencil_enable;
  depth_state.front = Stencil(desc.depth_stencil.front_face, desc.depth_stencil);
  depth_state.back = Stencil(desc.depth_stencil.back_face, desc.depth_stencil);
  VkPipelineColorBlendStateCreateInfo blend{
      VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  blend.attachmentCount = static_cast<u32>(desc.color_formats.size());
  blend.pAttachments = blend_attachments.data();
  constexpr VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                               VK_DYNAMIC_STATE_STENCIL_REFERENCE,
                                               VK_DYNAMIC_STATE_BLEND_CONSTANTS};
  const VkPipelineDynamicStateCreateInfo dynamic{
      VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, 4, dynamic_states};
  VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
  rendering.colorAttachmentCount = blend.attachmentCount;
  rendering.pColorAttachmentFormats = formats.data();
  rendering.depthAttachmentFormat = depth;
  rendering.stencilAttachmentFormat = stencil ? depth : VK_FORMAT_UNDEFINED;
  VkGraphicsPipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                        &rendering};
  VkPipelineTessellationStateCreateInfo tess_state{
      VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO};
  tess_state.patchControlPoints = desc.patch_control_points;
  pipeline.stageCount = stage_count;
  pipeline.pStages = stages.data();
  pipeline.pVertexInputState = &vertex_input;
  pipeline.pInputAssemblyState = &assembly;
  pipeline.pTessellationState = tess_requested ? &tess_state : nullptr;
  pipeline.pViewportState = &viewport;
  pipeline.pRasterizationState = &raster;
  pipeline.pMultisampleState = &samples;
  pipeline.pDepthStencilState = &depth_state;
  pipeline.pColorBlendState = &blend;
  pipeline.pDynamicState = &dynamic;
  pipeline.layout = layout;
  pipeline.basePipelineHandle = VK_NULL_HANDLE;
  pipeline.basePipelineIndex = -1;
  object.pipeline = VK_NULL_HANDLE;

  VkResult res =
      vkCreateGraphicsPipelines(device, pipeline_cache, 1, &pipeline, nullptr, &object.pipeline);
  if ((res != VK_SUCCESS || object.pipeline == VK_NULL_HANDLE) &&
      pipeline_cache != VK_NULL_HANDLE) {
    MOSAIC_LOG_WARN(logcat::LogRhi,
                    "Creating graphics pipeline '{}' from the pipeline cache returned {} with a {} "
                    "handle; retrying without the cache",
                    desc.debug_name, VkResultName(res),
                    object.pipeline == VK_NULL_HANDLE ? "null" : "valid");
    object.pipeline = VK_NULL_HANDLE;
    res =
        vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &object.pipeline);
  }
  if (res != VK_SUCCESS)
    return VkStatus(res, "Create Vulkan graphics pipeline");
  if (object.pipeline == VK_NULL_HANDLE)
    return Failure("Create Vulkan graphics pipeline returned VK_SUCCESS with a null handle");
  if (!desc.debug_name.empty()) {
    SetDebugObjectName(VK_OBJECT_TYPE_PIPELINE, VkHandleToU64(object.pipeline), desc.debug_name);
  }
  NotePipelineCompiled();
  return {};
}
} /* namespace mosaic::rhi::detail */