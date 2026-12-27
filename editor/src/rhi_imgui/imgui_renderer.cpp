#include "rhi_imgui/imgui_renderer.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <utility>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx/shader_hot_reload.hpp>

namespace mosaic::editor {

namespace {

MOSAIC_LOG_CATEGORY(LogImGui, "ImGui", ::mosaic::logging::Priority::Info);

constexpr u64 kMinGeometryBytes = 64u * 1024u;
constexpr u32 kLinearOutput = 1u;
constexpr u32 kBackdrop = 2u;
constexpr u32 kSrgbSource = 4u;
constexpr rhi::BarrierScope kSampledScope{rhi::PipelineStage::FragmentShader,
                                          rhi::AccessFlags::ShaderRead};
constexpr rhi::BarrierScope kCopyScope{rhi::PipelineStage::Transfer,
                                       rhi::AccessFlags::TransferWrite};

// Matches ImGuiPush in imgui_ui.slang.
struct PushData {
  f32 scale[2];
  f32 translate[2];
  f32 inv_target[2];
  u32 texture_slot;
  u32 sampler_slot;
  u32 flags;
};

static_assert(sizeof(void *) == sizeof(u64), "a texture handle is kept in BackendUserData");

[[nodiscard]] rhi::TextureHandle HandleOf(const ImTextureData &texture) noexcept {
  return rhi::TextureHandle::FromBits(std::bit_cast<u64>(texture.BackendUserData));
}

[[nodiscard]] bool IsSrgb(rhi::Format format) noexcept {
  return format == rhi::Format::R8G8B8A8_UNORM_SRGB || format == rhi::Format::B8G8R8A8_UNORM_SRGB;
}

[[nodiscard]] bool IsBackdrop(const ImDrawCmd &cmd) noexcept {
  return cmd.UserCallback == nullptr && cmd.ElemCount != 0 && cmd.TexRef._TexData == nullptr &&
         cmd.TexRef._TexID == kBackdropTexture;
}

// Only its address matters: a pass rebinds its state when it meets it.
void ResetRenderState(const ImDrawList *, const ImDrawCmd *) {}

// The rectangles of a texture that wait for an upload. `whole` is storage for a new texture's one.
[[nodiscard]] std::span<const ImTextureRect> PendingRects(const ImTextureData &texture,
                                                          ImTextureRect &whole) noexcept {
  if (texture.Status == ImTextureStatus_WantUpdates)
    return {texture.Updates.Data, static_cast<size_t>(texture.Updates.Size)};
  whole = {0, 0, static_cast<unsigned short>(texture.Width),
           static_cast<unsigned short>(texture.Height)};
  return {&whole, 1u};
}

} // namespace

struct ImGuiRenderer::Impl {
  struct Geometry {
    rhi::BufferHandle buffer{};
    std::span<std::byte> mapped{};
  };

  rhi::RhiDevice *device = nullptr;
  ImGuiIO *io = nullptr; // set once attached to a context
  ImGuiPlatformIO *platform_io = nullptr;
  rhi::Format target_format = rhi::Format::UNKNOWN;
  rhi::BoundSampler sampler{};
  rhi::ShaderHandle vertex_shader{};
  rhi::ShaderHandle fragment_shader{};
  rhi::PipelineHandle pipeline{};
  std::array<gfx::ShaderSubscription, 2> subscriptions{};
  // One buffer per frame in flight, vertices first and indices after them.
  std::array<Geometry, gfx::RenderContext::kMaxFramesInFlight> geometry{};
  u32 frame_slot = 0u;
  u64 index_offset = 0u;

  Impl() = default;
  Impl(const Impl &) = delete;
  Impl &operator=(const Impl &) = delete;

  ~Impl() {
    for (const Geometry &slot : geometry)
      if (slot.buffer)
        (void)device->Destroy(slot.buffer);
    if (pipeline)
      (void)device->Destroy(pipeline);
    if (vertex_shader)
      (void)device->Destroy(vertex_shader);
    if (fragment_shader)
      (void)device->Destroy(fragment_shader);
    if (sampler)
      (void)device->Destroy(sampler.handle);
  }

  [[nodiscard]] Result<rhi::PipelineHandle> CreatePipeline(rhi::ShaderHandle vertex,
                                                           rhi::ShaderHandle fragment) const {
    const std::array formats{target_format};
    rhi::GraphicsPipelineDesc desc{};
    desc.vertex = vertex;
    desc.fragment = fragment;
    desc.vertex_entry = "vertexMain";
    desc.fragment_entry = "fragmentMain";
    desc.color_formats = formats;
    desc.input_layout.stride = sizeof(ImDrawVert);
    desc.input_layout.elements = {
        {.semantic_name = "POSITION",
         .aligned_offset = offsetof(ImDrawVert, pos),
         .format = rhi::Format::R32G32_FLOAT},
        {.semantic_name = "TEXCOORD0",
         .aligned_offset = offsetof(ImDrawVert, uv),
         .format = rhi::Format::R32G32_FLOAT},
        {.semantic_name = "COLOR0",
         .aligned_offset = offsetof(ImDrawVert, col),
         .format = rhi::Format::R8G8B8A8_UNORM},
    };
    desc.rasterizer.cull_mode = rhi::CullMode::NONE;
    auto &blend = desc.blend.render_target[0];
    blend.blend_enable = true;
    blend.src_blend = rhi::BlendFactor::ONE;
    blend.dst_blend = rhi::BlendFactor::INV_SRC_ALPHA;
    blend.src_blend_alpha = rhi::BlendFactor::ONE;
    blend.dst_blend_alpha = rhi::BlendFactor::INV_SRC_ALPHA;
    desc.debug_name = "ImGui";
    return device->CreateGraphicsPipeline(desc);
  }

  [[nodiscard]] bool Reload(const gfx::ShaderReloadEvent &event) {
    const bool is_vertex = event.stage == rhi::ShaderStage::Vertex;
    const auto built = CreatePipeline(is_vertex ? event.new_shader : vertex_shader,
                                      is_vertex ? fragment_shader : event.new_shader);
    if (!built) {
      LOG_WARN(LogImGui, "Reloading {} failed: {}", event.filename, built.error().message);
      return false;
    }
    rhi::ShaderHandle &shader = is_vertex ? vertex_shader : fragment_shader;
    (void)device->Destroy(pipeline);
    (void)device->Destroy(shader);
    pipeline = *built;
    shader = event.new_shader;
    return true;
  }

  // The device releases the texture only after the frames that may sample it.
  void DestroyTexture(ImTextureData &texture) {
    (void)device->Destroy(HandleOf(texture));
    texture.SetTexID(ImTextureID_Invalid);
    texture.BackendUserData = nullptr;
    texture.SetStatus(ImTextureStatus_Destroyed);
  }

  [[nodiscard]] VoidResult UpdateTextures(const ImVector<ImTextureData *> &textures) {
    std::vector<ImTextureData *> pending;
    for (ImTextureData *texture : textures) {
      if (texture->Status == ImTextureStatus_WantCreate ||
          texture->Status == ImTextureStatus_WantUpdates) {
        pending.push_back(texture);
      } else if (texture->Status == ImTextureStatus_WantDestroy && texture->UnusedFrames > 0) {
        DestroyTexture(*texture);
      }
    }
    if (pending.empty())
      return {};

    VoidResult uploaded = Upload(pending);
    for (ImTextureData *texture : pending) {
      if (uploaded) {
        texture->SetStatus(ImTextureStatus_OK);
      } else if (texture->Status == ImTextureStatus_WantCreate && texture->BackendUserData) {
        (void)device->Destroy(HandleOf(*texture));
        texture->SetTexID(ImTextureID_Invalid);
        texture->BackendUserData = nullptr;
        texture->SetStatus(ImTextureStatus_WantCreate);
      }
    }
    return uploaded;
  }

  [[nodiscard]] VoidResult Upload(std::span<ImTextureData *const> textures) {
    u64 bytes = 0u;
    for (const ImTextureData *texture : textures) {
      MOSAIC_ASSERT(texture->Format == ImTextureFormat_RGBA32, "the font atlas must be RGBA32");
      ImTextureRect whole{};
      for (const ImTextureRect &rect : PendingRects(*texture, whole))
        bytes += u64{rect.w} * rect.h * 4u;
    }
    if (bytes == 0u) {
      return {};
    }
    MOSAIC_TRY_ASSIGN(const rhi::BufferHandle staging,
                      device->CreateBuffer({.size = bytes,
                                            .usage = rhi::BufferUsage::TransferSource,
                                            .memory = rhi::MemoryAccess::Upload,
                                            .debug_name = "ImGuiStaging"}));
    VoidResult copied = CopyTextures(staging, textures);
    (void)device->Destroy(staging);
    return copied;
  }

  // Submitted apart from the frame, so that the textures stay right if the frame is abandoned.
  [[nodiscard]] VoidResult CopyTextures(rhi::BufferHandle staging,
                                        std::span<ImTextureData *const> textures) {
    MOSAIC_TRY_ASSIGN(const std::span<std::byte> mapped, device->MapBuffer(staging));
    MOSAIC_TRY_ASSIGN(rhi::CommandEncoder encoder, device->BeginCommands(rhi::QueueType::Graphics));
    u64 offset = 0u;
    for (ImTextureData *texture : textures) {
      const bool is_new = texture->Status == ImTextureStatus_WantCreate;
      if (is_new) {
        MOSAIC_TRY_ASSIGN(
            const rhi::BoundTexture created,
            device->CreateBoundTexture(
                {.format = rhi::Format::R8G8B8A8_UNORM,
                 .width = static_cast<u32>(texture->Width),
                 .height = static_cast<u32>(texture->Height),
                 .usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
                 .debug_name = "ImGuiTexture"}));
        texture->SetTexID(created.sampled_slot);
        texture->BackendUserData = std::bit_cast<void *>(created.handle.Bits());
      }
      const rhi::TextureHandle handle = HandleOf(*texture);
      MOSAIC_TRY(gfx::TransitionColorTexture(
          encoder, handle, is_new ? rhi::BarrierScope{} : kSampledScope, kCopyScope,
          is_new ? rhi::ImageLayout::Undefined : rhi::ImageLayout::ShaderReadOnly,
          rhi::ImageLayout::TransferDestination));
      ImTextureRect whole{};
      for (const ImTextureRect &rect : PendingRects(*texture, whole)) {
        const u64 start = offset;
        const size_t row_bytes = size_t{rect.w} * 4u;
        for (int row = 0; row < rect.h; ++row, offset += row_bytes)
          std::memcpy(mapped.data() + offset, texture->GetPixelsAt(rect.x, rect.y + row),
                      row_bytes);
        MOSAIC_TRY(encoder.CopyBufferToTexture(
            staging, handle, rhi::ImageLayout::TransferDestination,
            {.buffer_offset = start,
             .texture = {.x = rect.x, .y = rect.y, .width = rect.w, .height = rect.h}}));
      }
      MOSAIC_TRY(gfx::TransitionColorTexture(encoder, handle, kCopyScope, kSampledScope,
                                             rhi::ImageLayout::TransferDestination,
                                             rhi::ImageLayout::ShaderReadOnly));
    }
    MOSAIC_TRY(device->FlushMappedBuffer(staging));
    MOSAIC_TRY(device->Submit(std::move(encoder)));
    return {};
  }

  [[nodiscard]] VoidResult UploadGeometry(const ImDrawData &draw_data) {
    const u64 vertex_bytes = static_cast<u64>(draw_data.TotalVtxCount) * sizeof(ImDrawVert);
    const u64 bytes = vertex_bytes + static_cast<u64>(draw_data.TotalIdxCount) * sizeof(ImDrawIdx);
    frame_slot = (frame_slot + 1u) % static_cast<u32>(geometry.size());
    index_offset = vertex_bytes;
    if (bytes == 0u)
      return {};

    Geometry &slot = geometry[frame_slot];
    if (slot.mapped.size() < bytes) {
      if (slot.buffer)
        (void)device->Destroy(slot.buffer); // released once the GPU is done with it
      slot = {};
      MOSAIC_TRY_ASSIGN(
          slot.buffer,
          device->CreateBuffer({.size = std::bit_ceil(std::max(bytes, kMinGeometryBytes)),
                                .usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::Index,
                                .memory = rhi::MemoryAccess::Upload,
                                .debug_name = "ImGuiGeometry"}));
      MOSAIC_TRY_ASSIGN(slot.mapped, device->MapBuffer(slot.buffer));
    }
    MOSAIC_TRY(device->WaitForBufferReuse(slot.buffer));

    std::byte *vertices = slot.mapped.data();
    std::byte *indices = vertices + vertex_bytes;
    for (const ImDrawList *list : draw_data.CmdLists) {
      vertices =
          std::ranges::copy(
              std::as_bytes(std::span(list->VtxBuffer.begin(), list->VtxBuffer.end())), vertices)
              .out;
      indices =
          std::ranges::copy(
              std::as_bytes(std::span(list->IdxBuffer.begin(), list->IdxBuffer.end())), indices)
              .out;
    }
    return device->FlushMappedBuffer(slot.buffer, 0u, bytes);
  }

  // `width` and `height` are the target's size in pixels.
  [[nodiscard]] VoidResult Record(gfx::RenderPassCtx &ctx, const ImGuiDrawInput &input,
                                  std::span<const gfx::GraphHandle> sampled, f32 width,
                                  f32 height) const {
    const ImDrawData &draw_data = *input.draw_data;
    rhi::CommandEncoder &encoder = ctx.encoder;
    const std::array colors{rhi::RenderingAttachment{.texture = ctx.Texture(input.target)}};
    MOSAIC_TRY_ASSIGN(rhi::RenderScope scope,
                      rhi::RenderScope::Begin(encoder, {.width = static_cast<u32>(width),
                                                        .height = static_cast<u32>(height),
                                                        .colors = colors}));
    const rhi::BufferHandle buffer = geometry[frame_slot].buffer;
    const auto bind = [&]() -> VoidResult {
      MOSAIC_TRY(encoder.BindPipeline(pipeline));
      MOSAIC_TRY(encoder.SetViewport({.w = width, .h = height}));
      if (draw_data.TotalVtxCount > 0) {
        MOSAIC_TRY(encoder.BindVertexBuffer(0u, buffer));
        MOSAIC_TRY(encoder.BindIndexBuffer(
            buffer, sizeof(ImDrawIdx) == 2u ? rhi::IndexFormat::UINT16 : rhi::IndexFormat::UINT32,
            index_offset));
      }
      return {};
    };
    MOSAIC_TRY(bind());

    const ImVec2 origin = draw_data.DisplayPos;
    const ImVec2 clip_scale = draw_data.FramebufferScale;
    PushData push{};
    push.scale[0] = 2.0f / draw_data.DisplaySize.x;
    push.scale[1] = -2.0f / draw_data.DisplaySize.y; // clip space +Y is up
    push.translate[0] = -1.0f - origin.x * push.scale[0];
    push.translate[1] = 1.0f - origin.y * push.scale[1];
    push.inv_target[0] = 1.0f / width;
    push.inv_target[1] = 1.0f / height;
    push.sampler_slot = sampler.slot;
    const u32 output_flags = IsSrgb(target_format) ? kLinearOutput : 0u;
    std::vector<std::pair<u32, rhi::Format>> slot_formats;
    slot_formats.reserve(sampled.size());
    for (const gfx::GraphHandle h : sampled) {
      slot_formats.emplace_back(ctx.BindlessSlot(h), ctx.TextureFormat(h));
    }

    const bool has_range = input.cmd_end > 0u;
    bool from_glass = false;
    u32 cmd_index = 0u;
    u32 first_vertex = 0u;
    u32 first_index = 0u;
    for (const ImDrawList *list : draw_data.CmdLists) {
      for (const ImDrawCmd &cmd : list->CmdBuffer) {
        const u32 current_cmd = cmd_index++;
        const bool backdrop = IsBackdrop(cmd);
        from_glass = from_glass || backdrop;
        if (has_range) {
          if (current_cmd < input.cmd_begin || current_cmd >= input.cmd_end)
            continue;
        } else if ((input.layer == UiLayer::BelowGlass && from_glass) ||
                   (input.layer == UiLayer::FromGlass && !from_glass)) {
          continue;
        }
        if (cmd.UserCallback) {
          if (cmd.UserCallback == &ResetRenderState) {
            MOSAIC_TRY(bind());
          } else {
            cmd.UserCallback(list, &cmd);
          }
          continue;
        }

        const auto pixel = [](f32 value, f32 limit) {
          return static_cast<i32>(std::clamp(value, 0.0f, limit));
        };
        const i32 left = pixel((cmd.ClipRect.x - origin.x) * clip_scale.x, width);
        const i32 top = pixel((cmd.ClipRect.y - origin.y) * clip_scale.y, height);
        const i32 right = pixel((cmd.ClipRect.z - origin.x) * clip_scale.x, width);
        const i32 bottom = pixel((cmd.ClipRect.w - origin.y) * clip_scale.y, height);
        if (right <= left || bottom <= top || cmd.ElemCount == 0)
          continue;

        push.texture_slot =
            backdrop ? ctx.BindlessSlot(input.backdrop) : static_cast<u32>(cmd.GetTexID());
        if (!backdrop && push.texture_slot == 0u)
          continue;
        rhi::Format source_format = rhi::Format::UNKNOWN;
        if (backdrop) {
          source_format = ctx.TextureFormat(input.backdrop);
        } else {
          for (const auto &[slot, fmt] : slot_formats) {
            if (slot == push.texture_slot) {
              source_format = fmt;
              break;
            }
          }
        }
        push.flags =
            output_flags | (backdrop ? kBackdrop : 0u) | (IsSrgb(source_format) ? kSrgbSource : 0u);

        MOSAIC_TRY(gfx::PushConstants(encoder, push));
        MOSAIC_TRY(
            encoder.SetScissor({left, top, static_cast<u32>(right), static_cast<u32>(bottom)}));
        MOSAIC_TRY(encoder.DrawIndexed(cmd.ElemCount, 1u, first_index + cmd.IdxOffset,
                                       static_cast<i32>(first_vertex + cmd.VtxOffset)));
      }
      first_vertex += static_cast<u32>(list->VtxBuffer.Size);
      first_index += static_cast<u32>(list->IdxBuffer.Size);
    }
    return scope.End();
  }
};

ImGuiRenderer::ImGuiRenderer() noexcept = default;
ImGuiRenderer::ImGuiRenderer(ImGuiRenderer &&) noexcept = default;

ImGuiRenderer &ImGuiRenderer::operator=(ImGuiRenderer &&other) noexcept {
  if (this != &other) {
    Destroy();
    impl_ = std::move(other.impl_);
  }
  return *this;
}

ImGuiRenderer::~ImGuiRenderer() { Destroy(); }

Result<ImGuiRenderer> ImGuiRenderer::Create(rhi::RhiDevice &device, const Assets &assets,
                                            rhi::Format target_format) {
  if (ImGui::GetCurrentContext() == nullptr)
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "No current ImGui context"});
  ImGuiIO &io = ImGui::GetIO();
  if (io.BackendRendererUserData != nullptr) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "The ImGui context already has a renderer backend"});
  }

  ImGuiRenderer renderer;
  renderer.impl_ = std::make_unique<Impl>();
  Impl &impl = *renderer.impl_;
  impl.device = &device;
  impl.target_format = target_format;
  MOSAIC_TRY_ASSIGN(impl.vertex_shader,
                    gfx::LoadShaderModule(device, assets, "shaders/imgui_ui.vertex.spv",
                                          rhi::ShaderStage::Vertex, sizeof(PushData)));
  MOSAIC_TRY_ASSIGN(impl.fragment_shader,
                    gfx::LoadShaderModule(device, assets, "shaders/imgui_ui.fragment.spv",
                                          rhi::ShaderStage::Fragment, sizeof(PushData)));
  MOSAIC_TRY_ASSIGN(impl.sampler,
                    device.CreateBoundSampler({.debug_name = "ImGui",
                                               .filter = rhi::FilterMode::BILINEAR,
                                               .address_u = rhi::TextureAddressMode::CLAMP,
                                               .address_v = rhi::TextureAddressMode::CLAMP,
                                               .address_w = rhi::TextureAddressMode::CLAMP}));
  MOSAIC_TRY_ASSIGN(impl.pipeline, impl.CreatePipeline(impl.vertex_shader, impl.fragment_shader));

  impl.io = &io;
  impl.platform_io = &ImGui::GetPlatformIO();
  io.BackendRendererName = "mosaic_rhi";
  io.BackendRendererUserData = &impl;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures;
  impl.platform_io->DrawCallback_ResetRenderState = &ResetRenderState;
  return renderer;
}

void ImGuiRenderer::Destroy() noexcept {
  if (!impl_)
    return;
  if (impl_->io != nullptr) {
    for (ImTextureData *texture : impl_->platform_io->Textures) {
      // An atlas shared with another context stays for it.
      if (texture->RefCount == 1 && texture->BackendUserData != nullptr)
        impl_->DestroyTexture(*texture);
    }
    impl_->io->BackendRendererName = nullptr;
    impl_->io->BackendRendererUserData = nullptr;
    impl_->io->BackendFlags &=
        ~(ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures);
    impl_->platform_io->ClearRendererHandlers();
  }
  impl_.reset();
}

void ImGuiRenderer::AttachHotReload(gfx::ShaderHotReloader &reloader) {
  if (!impl_)
    return;
  const auto reload = [impl = impl_.get()](const gfx::ShaderReloadEvent &event) {
    return impl->Reload(event);
  };
  impl_->subscriptions = {
      reloader.Subscribe("imgui_ui.vertex.spv", rhi::ShaderStage::Vertex, reload),
      reloader.Subscribe("imgui_ui.fragment.spv", rhi::ShaderStage::Fragment, reload)};
}

void ImGuiRenderer::Prepare(gfx::FrameBuilder &frame, const ImDrawData &draw_data) {
  if (!impl_ || frame.IsSkipped())
    return;
  VoidResult result =
      draw_data.Textures ? impl_->UpdateTextures(*draw_data.Textures) : VoidResult{};
  if (result)
    result = impl_->UploadGeometry(draw_data);
  if (!result)
    frame.Fail(std::move(result).error());
}

void ImGuiRenderer::AddToGraph(gfx::FrameBuilder &frame, const ImGuiDrawInput &input) {
  if (!impl_ || frame.IsSkipped())
    return;
  MOSAIC_ASSERT(input.draw_data != nullptr, "ImGuiDrawInput::draw_data is required");
  const bool has_range = input.cmd_end > 0u;
  bool backdrop = false;
  if (has_range) {
    u32 idx = 0u;
    for (const ImDrawList *list : input.draw_data->CmdLists) {
      for (const ImDrawCmd &cmd : list->CmdBuffer) {
        if (idx >= input.cmd_begin && idx < input.cmd_end && IsBackdrop(cmd)) {
          backdrop = true;
          break;
        }
        ++idx;
      }
      if (backdrop)
        break;
    }
  } else {
    backdrop = input.layer != UiLayer::BelowGlass && UsesBackdrop(*input.draw_data);
  }
  if (backdrop && !input.backdrop) {
    frame.Fail({ErrorCategory::InvalidArgument,
                "ImGui draws with kBackdropTexture but no backdrop was given"});
    return;
  }

  constexpr std::array<const char *, 8> kGlassPassNames = {
      "ImGuiGlassLayer0", "ImGuiGlassLayer1", "ImGuiGlassLayer2", "ImGuiGlassLayer3",
      "ImGuiGlassLayer4", "ImGuiGlassLayer5", "ImGuiGlassLayer6", "ImGuiGlassLayer7",
  };
  const char *name =
      has_range
          ? (backdrop
                 ? kGlassPassNames[std::min<size_t>(input.pass_index, kGlassPassNames.size() - 1u)]
                 : "ImGuiBelowGlass")
      : input.layer == UiLayer::BelowGlass ? "ImGuiBelowGlass"
      : input.layer == UiLayer::FromGlass  ? "ImGuiFromGlass"
                                           : "ImGui";
  gfx::PassBuilder pass = frame.AddPass(name);
  pass.Write(input.target);
  for (const gfx::GraphHandle handle : input.sampled)
    pass.Read(handle);
  if (backdrop)
    pass.Read(input.backdrop);

  const auto [width, height] = frame.Extent(input.target);
  pass.Execute(
      [impl = impl_.get(), input, sampled = std::vector(input.sampled.begin(), input.sampled.end()),
       width = static_cast<f32>(width), height = static_cast<f32>(height)](
          gfx::RenderPassCtx &ctx) { return impl->Record(ctx, input, sampled, width, height); });
}

bool ImGuiRenderer::UsesBackdrop(const ImDrawData &draw_data) noexcept {
  return std::ranges::any_of(draw_data.CmdLists, [](const ImDrawList *list) {
    return std::ranges::any_of(list->CmdBuffer, IsBackdrop);
  });
}

std::vector<GlassSlice> ImGuiRenderer::PlanGlassLayers(const ImDrawData &draw_data) {
  constexpr u32 kMaxGlassLayers = 6u;
  std::vector<GlassSlice> slices;
  std::vector<ImVec4> active_rects;
  u32 glass_layers = 0u;
  u32 cmd_index = 0u;
  bool in_glass = false;
  u32 slice_start = 0u;

  const auto overlaps = [](const ImVec4 &a, const ImVec4 &b) noexcept {
    return a.x < b.z && a.z > b.x && a.y < b.w && a.w > b.y;
  };

  for (const ImDrawList *list : draw_data.CmdLists) {
    for (const ImDrawCmd &cmd : list->CmdBuffer) {
      if (IsBackdrop(cmd)) {
        const ImVec4 &rect = cmd.ClipRect;
        if (!in_glass) {
          if (cmd_index > slice_start) {
            slices.push_back(
                {.first_cmd = slice_start, .end_cmd = cmd_index, .uses_backdrop = false});
          }
          slice_start = cmd_index;
          in_glass = true;
          glass_layers = 1u;
          active_rects.clear();
          active_rects.push_back(rect);
        } else {
          const bool hits =
              std::ranges::any_of(active_rects, [&](const ImVec4 &r) { return overlaps(rect, r); });
          if (hits && glass_layers < kMaxGlassLayers) {
            slices.push_back(
                {.first_cmd = slice_start, .end_cmd = cmd_index, .uses_backdrop = true});
            slice_start = cmd_index;
            ++glass_layers;
            active_rects.clear();
          }
          active_rects.push_back(rect);
        }
      }
      ++cmd_index;
    }
  }
  if (cmd_index > slice_start) {
    slices.push_back({.first_cmd = slice_start, .end_cmd = cmd_index, .uses_backdrop = in_glass});
  }
  return slices;
}

} // namespace mosaic::editor
