#pragma once

// Advanced API: may change in a minor release. See docs/reference/versioning-and-abi.md.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <glm/vec4.hpp>

#include <mosaic/base/check.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/gfx/pass.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::gfx {

/// Packs a linear RGBA float4 color (clamped to [0, 1]) into a little-endian R8G8B8A8_UNORM 32-bit
/// unsigned integer for compact GPU vertex attributes.
[[nodiscard]] MOSAIC_INLINE u32 PackRGBA8(const glm::vec4 &color) noexcept {
  const auto pack_channel = [](f32 v) noexcept -> u32 {
    const f32 clamped = std::clamp(v, 0.0f, 1.0f);
    return static_cast<u32>(clamped * 255.0f + 0.5f) & 0xFFu;
  };
  return pack_channel(color.r) | (pack_channel(color.g) << 8u) | (pack_channel(color.b) << 16u) |
         (pack_channel(color.a) << 24u);
}

/// Move-only wrapper for RHI resource handles that clears the moved-from handle on move
/// construction and move assignment. It has no device, so it cannot destroy: call Destroy before
/// overwriting or dropping a held handle, which is asserted.
template <typename HandleT> class MovableHandle {
public:
  constexpr MovableHandle() noexcept = default;
  constexpr MovableHandle(HandleT handle) noexcept : value_(handle) {}
  constexpr ~MovableHandle() { MOSAIC_ASSERT(!value_, "MovableHandle dropped without Destroy"); }

  MovableHandle(const MovableHandle &) = delete;
  MovableHandle &operator=(const MovableHandle &) = delete;

  constexpr MovableHandle(MovableHandle &&other) noexcept
      : value_(std::exchange(other.value_, HandleT{})) {}

  constexpr MovableHandle &operator=(MovableHandle &&other) noexcept {
    if (this != &other) {
      MOSAIC_ASSERT(!value_, "MovableHandle overwritten without Destroy");
      value_ = std::exchange(other.value_, HandleT{});
    }
    return *this;
  }

  constexpr MovableHandle &operator=(HandleT handle) noexcept {
    MOSAIC_ASSERT(!value_, "MovableHandle overwritten without Destroy");
    value_ = handle;
    return *this;
  }

  [[nodiscard]] constexpr HandleT Get() const noexcept { return value_; }
  [[nodiscard]] constexpr operator HandleT() const noexcept { return value_; }
  [[nodiscard]] constexpr explicit operator bool() const noexcept {
    return static_cast<bool>(value_);
  }

  [[nodiscard]] constexpr HandleT Release() noexcept { return std::exchange(value_, HandleT{}); }

  void Destroy(rhi::RhiDevice &device) noexcept {
    if (value_) {
      (void)device.Destroy(value_);
      value_ = HandleT{};
    }
  }

private:
  HandleT value_{};
};

/// RAII GPU timestamp scope that guarantees EndTimestamp() is called on every normal or
/// early-return exit path whenever BeginTimestamp() succeeded. It must end before the encoder is
/// submitted.
class ScopedGpuTimestamp {
public:
  ScopedGpuTimestamp(rhi::CommandEncoder &enc, std::string_view label, bool enabled) noexcept
      : enc_(enabled ? &enc : nullptr) {
    if (enc_ != nullptr) {
      if (auto res = enc_->BeginTimestamp(label); res) {
        active_ = true;
      }
    }
  }

  ScopedGpuTimestamp(const ScopedGpuTimestamp &) = delete;
  ScopedGpuTimestamp &operator=(const ScopedGpuTimestamp &) = delete;

  ScopedGpuTimestamp(ScopedGpuTimestamp &&other) noexcept
      : enc_(std::exchange(other.enc_, nullptr)), active_(std::exchange(other.active_, false)) {}

  ScopedGpuTimestamp &operator=(ScopedGpuTimestamp &&other) noexcept {
    if (this != &other) {
      End();
      enc_ = std::exchange(other.enc_, nullptr);
      active_ = std::exchange(other.active_, false);
    }
    return *this;
  }

  void End() noexcept {
    if (active_ && enc_ != nullptr) {
      (void)enc_->EndTimestamp();
      active_ = false;
    }
  }

  ~ScopedGpuTimestamp() noexcept { End(); }

private:
  rhi::CommandEncoder *enc_ = nullptr;
  bool active_ = false;
};

/// Loads a shader from the virtual Assets system (when non-null) or directly from disk and creates
/// an RHI shader module, which the caller destroys. name is the path of the cooked shader without
/// the extension, such as "assets/shaders/ui_quad.vertex": the device's shader_extension completes
/// it. push_constant_bytes is the size of the C++ struct pushed to the shader: when nonzero and the
/// pack ships the shader's .json sidecar, a stage that declares a push-constant block of another
/// size fails to load.
[[nodiscard]] MOSAIC_GFX_API Result<rhi::ShaderHandle>
LoadShaderModule(rhi::RhiDevice &device, const Assets *assets, std::string_view name,
                 rhi::ShaderStage stage, u32 push_constant_bytes = 0u);

[[nodiscard]] inline Result<rhi::ShaderHandle>
LoadShaderModule(rhi::RhiDevice &device, const Assets &assets, std::string_view name,
                 rhi::ShaderStage stage, u32 push_constant_bytes = 0u) {
  return LoadShaderModule(device, &assets, name, stage, push_constant_bytes);
}

/// Creates a host-visible buffer holding a copy of data, which the caller destroys.
[[nodiscard]] inline Result<rhi::BufferHandle>
CreateUploadBuffer(rhi::RhiDevice &device, rhi::BufferUsage usage, std::span<const std::byte> data,
                   std::string_view debug_name = {}) {
  MOSAIC_TRY_ASSIGN(const rhi::BufferHandle buffer,
                    device.CreateBuffer({.size = data.size(),
                                         .usage = usage,
                                         .memory = rhi::MemoryAccess::Upload,
                                         .debug_name = debug_name}));
  VoidResult written{};
  if (const auto mapped = device.MapBuffer(buffer); !mapped) {
    written = std::unexpected(mapped.error());
  } else if (mapped->size() < data.size()) {
    written = std::unexpected(
        Error{ErrorCategory::DeviceFailure, "Mapped buffer is smaller than the upload"});
  } else {
    std::memcpy(mapped->data(), data.data(), data.size());
    written = device.FlushMappedBuffer(buffer, 0u, data.size());
  }
  if (!written) {
    (void)device.Destroy(buffer);
    return std::unexpected(written.error());
  }
  return buffer;
}

/// Pipeline of a full-screen triangle (vertexMain, fragmentMain) with no depth test or culling.
/// The description views color_formats.
[[nodiscard]] inline rhi::GraphicsPipelineDesc
MakeFullscreenPipelineDesc(rhi::ShaderHandle vertex, rhi::ShaderHandle fragment,
                           std::span<const rhi::Format> color_formats) {
  rhi::GraphicsPipelineDesc desc{};
  desc.vertex = vertex;
  desc.fragment = fragment;
  desc.vertex_entry = "vertexMain";
  desc.fragment_entry = "fragmentMain";
  desc.color_formats = color_formats;
  desc.depth_format = rhi::Format::UNKNOWN;
  desc.rasterizer.cull_mode = rhi::CullMode::NONE;
  desc.front_face = rhi::FrontFace::CounterClockwise;
  desc.depth_stencil.depth_enable = false;
  desc.depth_stencil.depth_write_mask = false;
  return desc;
}

/// Type-safe push-constant upload wrapper enforcing trivial copyability and the RHI push-constant
/// byte budget at compile time.
template <typename T>
[[nodiscard]] MOSAIC_INLINE VoidResult PushConstants(rhi::CommandEncoder &enc, const T &value,
                                                     u32 offset = 0u) {
  static_assert(std::is_trivially_copyable_v<T>,
                "PushConstants payload must be trivially copyable.");
  static_assert(sizeof(T) <= rhi::MaxPushConstants,
                "PushConstants payload exceeds rhi::MaxPushConstants.");
  return enc.PushConstants(
      offset, std::span<const std::byte>{std::as_bytes(std::span<const T, 1>(&value, 1u))});
}

/// Emits a single color-aspect Barrier transition for a texture.
[[nodiscard]] MOSAIC_INLINE VoidResult TransitionColorTexture(
    rhi::CommandEncoder &enc, rhi::TextureHandle texture, rhi::BarrierScope before,
    rhi::BarrierScope after, rhi::ImageLayout old_layout, rhi::ImageLayout new_layout,
    u32 first_mip = 0u, u32 mip_count = rhi::Remaining, u32 first_layer = 0u,
    u32 layer_count = rhi::Remaining) {
  const rhi::TextureBarrier barrier{
      .texture = texture,
      .before = before,
      .after = after,
      .old_layout = old_layout,
      .new_layout = new_layout,
      .range =
          {
              .aspects = rhi::ImageAspect::Color,
              .first_mip = first_mip,
              .mip_count = mip_count,
              .first_layer = first_layer,
              .layer_count = layer_count,
          },
  };
  const std::array<rhi::TextureBarrier, 1> list = {barrier};
  rhi::Barriers desc{};
  desc.textures = list;
  return enc.Barrier(desc);
}

/// Destroys a non-null RHI handle and resets it to empty.
template <typename Handle>
MOSAIC_INLINE void DestroyHandle(rhi::RhiDevice &device, Handle &handle) noexcept {
  if (handle) {
    (void)device.Destroy(handle);
    handle = {};
  }
}

/// Per-frame upload ring buffer for dynamic vertex streams (debug lines, HUD quads, etc.). Handles
/// frame-in-flight reuse waits, geometric growth, persistent host mapping and explicit mapped-range
/// flushes. Not thread safe. The destructor and move assignment release the buffers, so the ring
/// must not outlive the device it last uploaded with; Shutdown releases them early.
template <u32 Frames = 3u> class DynamicVertexRing {
public:
  static_assert(Frames > 0u, "DynamicVertexRing requires at least one frame slot.");

  DynamicVertexRing() = default;
  DynamicVertexRing(const DynamicVertexRing &) = delete;
  DynamicVertexRing &operator=(const DynamicVertexRing &) = delete;

  DynamicVertexRing(DynamicVertexRing &&other) noexcept
      : device_(std::exchange(other.device_, nullptr)), buffers_(std::move(other.buffers_)),
        mapped_(std::exchange(other.mapped_, {})),
        capacities_(std::exchange(other.capacities_, {})),
        frame_cursor_(std::exchange(other.frame_cursor_, 0u)) {}

  DynamicVertexRing &operator=(DynamicVertexRing &&other) noexcept {
    if (this != &other) {
      Release();
      device_ = std::exchange(other.device_, nullptr);
      buffers_ = std::move(other.buffers_);
      mapped_ = std::exchange(other.mapped_, {});
      capacities_ = std::exchange(other.capacities_, {});
      frame_cursor_ = std::exchange(other.frame_cursor_, 0u);
    }
    return *this;
  }

  ~DynamicVertexRing() { Release(); }

  /// Copies data into the next of Frames buffers and returns it (null for empty data). May block on
  /// the GPU, and fails if an unsubmitted encoder still references that buffer. min_capacity is the
  /// smallest buffer to create, in bytes.
  [[nodiscard]] Result<rhi::BufferHandle> Upload(rhi::RhiDevice &device,
                                                 std::span<const std::byte> data,
                                                 std::string_view debug_name,
                                                 u64 min_capacity = 4096u) {
    if (data.empty()) {
      return rhi::BufferHandle{};
    }

    const u32 slot = frame_cursor_ % Frames;
    frame_cursor_ = (frame_cursor_ + 1u) % Frames;

    const u64 required_bytes = static_cast<u64>(data.size());
    if (auto res = EnsureSlot(device, slot, required_bytes, debug_name, min_capacity); !res) {
      return std::unexpected(res.error());
    }

    rhi::BufferHandle vb = buffers_[slot].Get();
    if (auto wait_res = device.WaitForBufferReuse(vb); !wait_res) {
      return std::unexpected(wait_res.error());
    }

    std::memcpy(mapped_[slot].data(), data.data(), data.size());
    if (auto flush_res = device.FlushMappedBuffer(vb, 0u, required_bytes); !flush_res) {
      return std::unexpected(flush_res.error());
    }
    return vb;
  }

  void Shutdown(rhi::RhiDevice &device) noexcept {
    for (u32 i = 0u; i < Frames; ++i) {
      buffers_[i].Destroy(device);
      mapped_[i] = {};
      capacities_[i] = 0u;
    }
    frame_cursor_ = 0u;
    device_ = nullptr;
  }

private:
  void Release() noexcept {
    if (device_ != nullptr) {
      Shutdown(*device_);
    }
  }

  [[nodiscard]] VoidResult EnsureSlot(rhi::RhiDevice &device, u32 slot, u64 required_bytes,
                                      std::string_view debug_name, u64 min_capacity) {
    if (buffers_[slot] && capacities_[slot] >= required_bytes &&
        static_cast<u64>(mapped_[slot].size()) >= required_bytes) {
      return {};
    }

    const u64 prev_cap = capacities_[slot];
    if (buffers_[slot]) {
      buffers_[slot].Destroy(device);
      mapped_[slot] = {};
      capacities_[slot] = 0u;
    }

    u64 new_cap = std::max<u64>({min_capacity, prev_cap * u64{2}, u64{1}});
    while (new_cap < required_bytes) {
      new_cap *= u64{2};
    }

    rhi::BufferDesc desc{};
    desc.size = new_cap;
    desc.usage = rhi::BufferUsage::Vertex;
    desc.memory = rhi::MemoryAccess::Upload;
    desc.debug_name = debug_name;

    auto buf_res = device.CreateBuffer(desc);
    if (!buf_res) {
      return std::unexpected(buf_res.error());
    }
    rhi::BufferHandle handle = *buf_res;

    auto map_res = device.MapBuffer(handle);
    if (!map_res || static_cast<u64>(map_res->size()) < new_cap) {
      (void)device.Destroy(handle);
      return std::unexpected(Error{
          ErrorCategory::DeviceFailure,
          "DynamicVertexRing::EnsureSlot: failed to map vertex ring buffer",
      });
    }

    device_ = &device;
    buffers_[slot] = handle;
    mapped_[slot] = *map_res;
    capacities_[slot] = new_cap;
    return {};
  }

  rhi::RhiDevice *device_ = nullptr;
  std::array<MovableHandle<rhi::BufferHandle>, Frames> buffers_{};
  std::array<std::span<std::byte>, Frames> mapped_{};
  std::array<u64, Frames> capacities_{};
  u32 frame_cursor_ = 0u;
};

/// Per-frame upload ring buffer for bindless structured storage buffers (SSBOs). Manages creation,
/// bindless slot registration, reuse synchronization and mapped writes/flushes across frames in
/// flight. The destructor and move assignment release the buffers, so the ring must not outlive its
/// device; Destroy releases them early.
template <typename T, u32 Frames = 3u> class UploadStorageRing {
public:
  static_assert(std::is_trivially_copyable_v<T>,
                "UploadStorageRing element type must be trivially copyable.");
  static_assert(Frames > 0u, "UploadStorageRing requires at least one frame slot.");

  UploadStorageRing() = default;
  UploadStorageRing(const UploadStorageRing &) = delete;
  UploadStorageRing &operator=(const UploadStorageRing &) = delete;

  UploadStorageRing(UploadStorageRing &&other) noexcept
      : device_(std::exchange(other.device_, nullptr)), buffers_(std::move(other.buffers_)),
        bindless_slots_(std::exchange(other.bindless_slots_, {})),
        element_capacity_(std::exchange(other.element_capacity_, 0u)),
        frame_cursor_(std::exchange(other.frame_cursor_, 0u)) {}

  UploadStorageRing &operator=(UploadStorageRing &&other) noexcept {
    if (this != &other) {
      Release();
      device_ = std::exchange(other.device_, nullptr);
      buffers_ = std::move(other.buffers_);
      bindless_slots_ = std::exchange(other.bindless_slots_, {});
      element_capacity_ = std::exchange(other.element_capacity_, 0u);
      frame_cursor_ = std::exchange(other.frame_cursor_, 0u);
    }
    return *this;
  }

  ~UploadStorageRing() { Release(); }

  /// element_count is the capacity of each of the Frames buffers; replaces any earlier ones.
  [[nodiscard]] VoidResult Create(rhi::RhiDevice &device, u32 element_count,
                                  std::string_view debug_name) {
    if (element_count == 0u) {
      return std::unexpected(Error{
          ErrorCategory::InvalidArgument,
          "UploadStorageRing::Create: element_count must be > 0",
      });
    }

    Destroy(device);
    device_ = &device;

    rhi::BufferDesc desc{};
    desc.size = static_cast<u64>(element_count) * sizeof(T);
    desc.usage = rhi::BufferUsage::Storage;
    desc.memory = rhi::MemoryAccess::Upload;
    desc.debug_name = debug_name;

    for (u32 i = 0u; i < Frames; ++i) {
      auto buf_res = device.CreateBuffer(desc);
      if (!buf_res) {
        Destroy(device);
        return std::unexpected(buf_res.error());
      }
      buffers_[i] = *buf_res;

      auto slot_res = device.GetBindlessIndex(*buf_res, rhi::DescriptorTable::StorageBuffer);
      if (!slot_res) {
        Destroy(device);
        return std::unexpected(slot_res.error());
      }
      bindless_slots_[i] = *slot_res;
    }

    element_capacity_ = element_count;
    frame_cursor_ = 0u;
    return {};
  }

  /// Writes items from element 0 of the slot's buffer, waiting for the GPU. The wait only sees
  /// encoders that referenced the buffer: call CommandEncoder::UseResource(Buffer(slot)) in every
  /// encoder that reads it through its bindless index.
  [[nodiscard]] VoidResult WriteSlot(rhi::RhiDevice &device, u32 slot, std::span<const T> items) {
    const u32 idx = slot % Frames;
    if (!buffers_[idx]) {
      return std::unexpected(Error{
          ErrorCategory::DeviceFailure,
          "UploadStorageRing::WriteSlot: ring not initialized",
      });
    }
    if (items.size() > element_capacity_) {
      return std::unexpected(Error{
          ErrorCategory::InvalidArgument,
          "UploadStorageRing::WriteSlot: item count exceeds capacity",
      });
    }
    if (items.empty()) {
      return {};
    }

    rhi::BufferHandle buf = buffers_[idx].Get();
    if (auto wait_res = device.WaitForBufferReuse(buf); !wait_res) {
      return std::unexpected(wait_res.error());
    }
    auto map_res = device.MapBuffer(buf);
    if (!map_res) {
      return std::unexpected(map_res.error());
    }
    const u64 byte_size = static_cast<u64>(items.size()) * sizeof(T);
    if (map_res->size() < byte_size) {
      return std::unexpected(Error{
          ErrorCategory::DeviceFailure,
          "UploadStorageRing::WriteSlot: mapped buffer smaller than payload",
      });
    }
    std::memcpy(map_res->data(), items.data(), static_cast<std::size_t>(byte_size));
    return device.FlushMappedBuffer(buf, 0u, byte_size);
  }

  /// Returns the slot to use for this frame and moves to the next.
  [[nodiscard]] u32 AdvanceSlot() noexcept {
    const u32 slot = frame_cursor_ % Frames;
    frame_cursor_ = (frame_cursor_ + 1u) % Frames;
    return slot;
  }

  [[nodiscard]] rhi::BufferHandle Buffer(u32 slot) const noexcept {
    return buffers_[slot % Frames].Get();
  }

  [[nodiscard]] u32 BindlessSlot(u32 slot) const noexcept { return bindless_slots_[slot % Frames]; }

  [[nodiscard]] u32 Capacity() const noexcept { return element_capacity_; }
  [[nodiscard]] bool IsValid() const noexcept {
    return element_capacity_ > 0u && static_cast<bool>(buffers_[0]);
  }

  void Destroy(rhi::RhiDevice &device) noexcept {
    for (u32 i = 0u; i < Frames; ++i) {
      buffers_[i].Destroy(device);
      bindless_slots_[i] = 0u;
    }
    element_capacity_ = 0u;
    frame_cursor_ = 0u;
    device_ = nullptr;
  }

private:
  void Release() noexcept {
    if (device_ != nullptr) {
      Destroy(*device_);
    }
  }

  rhi::RhiDevice *device_ = nullptr;
  std::array<MovableHandle<rhi::BufferHandle>, Frames> buffers_{};
  std::array<u32, Frames> bindless_slots_{};
  u32 element_capacity_ = 0u;
  u32 frame_cursor_ = 0u;
};

} // namespace mosaic::gfx
