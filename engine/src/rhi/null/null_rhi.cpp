#include "../rhi_copy.hpp"

#include <bit>
#include <cstring>

namespace mosaic::rhi::detail {
namespace {

using Bytes = std::span<std::byte>;
using Tables = std::array<std::vector<u32>, TableCount>;

struct NullObject final : NativeObject {
  ~NullObject() override {
    if (tracked_counter && tracked_bytes)
      tracked_counter->fetch_sub(tracked_bytes, std::memory_order_relaxed);
    if (state_mutex && free_slots) {
      std::scoped_lock lock(*state_mutex);
      for (size_t i = 0; i < TableCount; ++i)
        if (descriptor[i] != InvalidIndex)
          (*free_slots)[i].push_back(descriptor[i]);
    }
  }
  std::mutex *state_mutex = nullptr;
  Tables *free_slots = nullptr;
  std::atomic<u64> *tracked_counter = nullptr;
  u64 tracked_bytes = 0;
  std::vector<std::byte> storage;
  Bytes data;
  TextureDesc texture;
  SwapchainDesc swapchain;
  std::vector<std::unique_ptr<NativeObject>> recycled_images;
  bool acquired = false;
};

/* A buffer fill has no source and repeats fill_value over `bytes`. */
struct CopyRows {
  std::byte *source;
  std::byte *destination;
  u64 source_row, destination_row;
  u64 source_slice, destination_slice;
  u64 rows, slices, bytes;
  u32 fill_value = 0;
};
struct NullEncoder final : NativeEncoder {
  std::vector<CopyRows> copies;
};

struct Surface {
  Bytes data;
  u64 row, slice;
};

u64 SubresourceSize(const TextureDesc &texture, u32 mip, ImageAspect aspect) {
  const auto block = Footprint(texture.format, aspect);
  u64 size = Blocks(MipExtent(texture.width, mip), block.width);
  if (!Multiply(size, Blocks(MipExtent(texture.height, mip), block.height)) ||
      !Multiply(size, MipExtent(texture.depth, mip)) ||
      !Multiply(size, u64(block.bytes) * texture.samples))
    return WholeSize;
  return size;
}

u64 PlaneSize(const TextureDesc &texture, ImageAspect aspect) {
  u64 size = 0;
  for (u32 mip = 0; mip < texture.mip_levels; ++mip) {
    const u64 level = SubresourceSize(texture, mip, aspect);
    if (level > WholeSize - size)
      return WholeSize;
    size += level;
  }
  return Multiply(size, texture.array_layers) ? size : WholeSize;
}

u64 TextureSize(const TextureDesc &texture) {
  const auto aspects = Aspects(texture.format);
  if (aspects == ImageAspect::Color)
    return PlaneSize(texture, ImageAspect::Color);
  const u64 depth = PlaneSize(texture, ImageAspect::Depth);
  const u64 stencil =
      Has(aspects, ImageAspect::Stencil) ? PlaneSize(texture, ImageAspect::Stencil) : 0;
  return stencil > WholeSize - depth ? WholeSize : depth + stencil;
}

bool SurfaceFits(const Surface &surface, u64 rows, u64 slices, u64 bytes) noexcept {
  if (!rows || !slices || !bytes)
    return true;
  u64 span = surface.slice;
  u64 row_span = surface.row;
  if (!Multiply(span, slices - 1u) || !Multiply(row_span, rows - 1u) ||
      row_span > WholeSize - bytes || span > WholeSize - (row_span + bytes))
    return false;
  return span + row_span + bytes <= surface.data.size();
}

bool TryRegionSurface(NullObject &object, const TextureRegion &region, Surface &out) noexcept {
  const auto &texture = object.texture;
  const auto block = Footprint(texture.format, region.aspect);
  if (!block.bytes || !block.width || !block.height || !texture.array_layers)
    return false;
  const u64 row = Blocks(MipExtent(texture.width, region.mip), block.width) * block.bytes;
  const u64 slice = row * Blocks(MipExtent(texture.height, region.mip), block.height);
  u64 offset = region.aspect == ImageAspect::Stencil ? PlaneSize(texture, ImageAspect::Depth) : 0;
  offset += PlaneSize(texture, region.aspect) / texture.array_layers * region.layer;
  for (u32 mip = 0; mip < region.mip; ++mip)
    offset += SubresourceSize(texture, mip, region.aspect);
  offset +=
      u64(region.z) * slice + region.y / block.height * row + region.x / block.width * block.bytes;
  if (offset > object.data.size())
    return false;
  out = {object.data.subspan(static_cast<size_t>(offset)), row, slice};
  return true;
}

class NullBackend final : public Backend {
public:
  NullBackend();
  Result<MemoryRequirements> Requirements(const BufferDesc &) override;
  Result<MemoryRequirements> Requirements(const TextureDesc &) override;
  Result<std::unique_ptr<NativeObject>> CreateObject(const CreateInfo &,
                                                     std::span<NativeObject *const>, u64) override;
  VoidResult SyncMapped(NativeObject &, u64, u64, bool) override { return {}; }
  Result<std::unique_ptr<NativeEncoder>> Begin(QueueType) override {
    return std::make_unique<NullEncoder>();
  }
  VoidResult Record(NativeEncoder &, const Operation &, std::span<NativeObject *const>) override;
  VoidResult Submit(QueueType, NativeEncoder *, u64, std::span<const NativeWait>,
                    NativeObject *) override;
  VoidResult SubmitBatch(QueueType, std::span<NativeEncoder *const>, u64,
                         std::span<const NativeWait>, NativeObject *) override;
  Result<u64> Query(QueueType queue) override { return completed_[QueueIndex(queue)].load(); }
  Result<bool> Wait(QueueType queue, u64 value, u64) override { return *Query(queue) >= value; }
  VoidResult Drain() override { return {}; }
  Result<NativeAcquisition> Acquire(NativeObject &, u64) override;
  Result<SwapchainStatus> Present(NativeObject &object, bool &released) override {
    static_cast<NullObject &>(object).acquired = false;
    released = true;
    return SwapchainStatus::Ready;
  }
  VoidResult Release(NativeObject &object) override {
    static_cast<NullObject &>(object).acquired = false;
    return {};
  }
  VoidResult RetireSwapchain(NativeObject &) override { return {}; }
  void RecycleBorrowed(NativeObject &swapchain, std::unique_ptr<NativeObject> image) override {
    if (image)
      static_cast<NullObject &>(swapchain).recycled_images.push_back(std::move(image));
  }
  [[nodiscard]] CompositeAlpha
  GetSwapchainCompositeAlpha(const NativeObject &object) const override {
    return static_cast<const NullObject &>(object).swapchain.composite_alpha;
  }
  [[nodiscard]] Format GetSwapchainFormat(const NativeObject &) const override {
    return Format::R8G8B8A8_UNORM;
  }
  [[nodiscard]] std::vector<GpuPassTiming> GetLastGpuTimings() const override { return {}; }
  [[nodiscard]] MemoryBudget QueryMemoryBudget() const override {
    constexpr u64 kDefaultNullBudgetBytes = u64{4} * 1024u * 1024u * 1024u;
    constexpr f32 kBytesToMb = 1.0f / (1024.0f * 1024.0f);
    const u64 used = allocated_bytes_.load(std::memory_order_relaxed);
    const u64 budget = std::max(used, kDefaultNullBudgetBytes);
    return MemoryBudget{.device_used_mb = static_cast<f32>(used) * kBytesToMb,
                        .device_budget_mb = static_cast<f32>(budget) * kBytesToMb,
                        .device_used_bytes = used,
                        .device_budget_bytes = budget};
  }

private:
  VoidResult Descriptor(NullObject &, DescriptorTable);
  VoidResult Back(NullObject &, u64, std::span<NativeObject *const>, u64);
  std::mutex state_mutex_;
  Tables free_;
  std::array<u32, TableCount> next_slot_{1, 1, 1, 1, 1};
  std::array<std::atomic<u64>, QueueCount> completed_{};
  std::atomic<u64> allocated_bytes_{0};
  u64 address_ = 256;
};

NullBackend::NullBackend() {
  caps.presentation = true;
  caps.descriptor_capacity = {16384, 4096, 8192, 2048, 256};
  caps.tessellation_shader = true;
  caps.sampler_anisotropy = true;
  caps.max_sampler_anisotropy = 16.0f;
  caps.depth_clamp = true;
  caps.shader_clip_distance = true;
  caps.max_tessellation_patch_size = 32u;
  caps.depth_resolve_min = true;
  caps.depth_resolve_max = true;
  caps.independent_depth_stencil_resolve = true;
  always_validate = true;
}
Result<MemoryRequirements> NullBackend::Requirements(const BufferDesc &desc) {
  const HeapKind kind = desc.memory == MemoryAccess::Upload     ? HeapKind::Upload
                        : desc.memory == MemoryAccess::Readback ? HeapKind::Readback
                                                                : HeapKind::GpuOnly;
  return MemoryRequirements{
      desc.size,           16,    desc.memory == MemoryAccess::Device ? 1u : 2u,
      MemoryClass::Buffer, false, kind};
}
Result<MemoryRequirements> NullBackend::Requirements(const TextureDesc &desc) {
  const u64 size = TextureSize(desc);
  if (size == WholeSize)
    return Failure("Texture memory requirement overflow");
  const HeapKind kind = (Has(desc.usage, TextureUsage::ColorAttachment) ||
                         Has(desc.usage, TextureUsage::DepthStencilAttachment))
                            ? HeapKind::RenderTargetTransient
                            : HeapKind::GpuOnly;
  return MemoryRequirements{size, 256, 1, MemoryClass::OptimalImage, false, kind};
}
VoidResult NullBackend::Descriptor(NullObject &object, DescriptorTable table) {
  std::scoped_lock lock(state_mutex_);
  const size_t index = static_cast<size_t>(table);
  auto &entries = free_[index];
  if (!entries.empty()) {
    object.descriptor[index] = entries.back();
    entries.pop_back();
    return {};
  }
  if (next_slot_[index] >= caps.descriptor_capacity[index])
    return Failure("Null descriptor table exhausted");
  object.descriptor[index] = next_slot_[index]++;
  return {};
}
VoidResult NullBackend::Back(NullObject &object, u64 size, std::span<NativeObject *const> parents,
                             u64 offset) {
  if (parents.empty()) {
    if (size > static_cast<u64>(object.storage.max_size()))
      return Failure("Null resource exceeds host addressable storage");
    object.storage.resize(static_cast<size_t>(size));
    object.data = object.storage;
    object.tracked_counter = &allocated_bytes_;
    object.tracked_bytes = size;
    allocated_bytes_.fetch_add(size, std::memory_order_relaxed);
  } else {
    object.data = static_cast<NullObject *>(parents[0])
                      ->data.subspan(static_cast<size_t>(offset), static_cast<size_t>(size));
  }
  return {};
}

Result<std::unique_ptr<NativeObject>>
NullBackend::CreateObject(const CreateInfo &info, std::span<NativeObject *const> parents,
                          u64 offset) {
  auto object = std::make_unique<NullObject>();
  object->state_mutex = &state_mutex_;
  object->free_slots = &free_;
  const auto result = std::visit(
      [&](const auto &desc) -> VoidResult {
        using T = std::decay_t<decltype(desc)>;
        if constexpr (std::is_same_v<T, BufferDesc>) {
          if (auto r = Back(*object, desc.size, parents, offset); !r)
            return r;
          if (desc.memory != MemoryAccess::Device)
            object->mapped = object->data;
          if (Has(desc.usage, BufferUsage::DeviceAddress)) {
            if (!parents.empty())
              object->address = parents[0]->address + offset;
            else {
              std::scoped_lock lock(state_mutex_);
              if (desc.size > WholeSize - address_ - 255)
                return Failure("Null device address space exhausted");
              object->address = address_;
              address_ += (desc.size + 255) & ~u64{255};
            }
          }
          if (Has(desc.usage, BufferUsage::Uniform))
            if (auto r = Descriptor(*object, DescriptorTable::UniformBuffer); !r)
              return r;
          if (Has(desc.usage, BufferUsage::Storage))
            return Descriptor(*object, DescriptorTable::StorageBuffer);
        } else if constexpr (std::is_same_v<T, TextureDesc>) {
          const auto requirements = Requirements(desc);
          if (!requirements)
            return std::unexpected(requirements.error());
          object->texture = desc;
          if (auto r = Back(*object, requirements->size, parents, offset); !r)
            return r;
          if (Has(desc.usage, TextureUsage::Sampled))
            if (auto r = Descriptor(*object, DescriptorTable::SampledImage); !r)
              return r;
          if (Has(desc.usage, TextureUsage::Storage))
            return Descriptor(*object, DescriptorTable::StorageImage);
        } else if constexpr (std::is_same_v<T, TextureViewDesc>) {
          if (desc.sampled)
            if (auto r = Descriptor(*object, DescriptorTable::SampledImage); !r)
              return r;
          if (desc.storage)
            return Descriptor(*object, DescriptorTable::StorageImage);
        } else if constexpr (std::is_same_v<T, SamplerDesc>) {
          return Descriptor(*object, DescriptorTable::Sampler);
        } else if constexpr (std::is_same_v<T, ShaderDesc>) {
          if (desc.bytecode.empty())
            return Invalid("Null shader requires non-empty bytecode");
        } else if constexpr (std::is_same_v<T, TransientHeapDesc>) {
          if (desc.memory_types != 0 && (desc.memory_types & 1u) == 0)
            return Invalid("Null heap requires device memory");
          if (auto r = Back(*object, desc.size, {}, 0); !r)
            return r;
          std::scoped_lock lock(state_mutex_);
          if (desc.size > WholeSize - address_ - 255)
            return Failure("Null device address space exhausted");
          object->memory_type = 0;
          object->heap_kind = desc.heap_kind;
          object->address = address_;
          address_ += (desc.size + 255) & ~u64{255};
        } else if constexpr (std::is_same_v<T, GraphicsPipelineDesc>) {
          if (desc.topology >= PrimitiveTopology::COUNT)
            return Invalid("Unsupported null graphics pipeline topology");
          const bool tess_requested =
              desc.topology == PrimitiveTopology::PATCHLIST || static_cast<bool>(desc.hull) ||
              static_cast<bool>(desc.domain) || desc.patch_control_points > 0u;
          if (tess_requested &&
              (!caps.tessellation_shader || desc.topology != PrimitiveTopology::PATCHLIST ||
               !desc.hull || !desc.domain || desc.patch_control_points < 1u ||
               desc.patch_control_points > caps.max_tessellation_patch_size))
            return Invalid("Invalid null tessellation pipeline state");
        } else if constexpr (std::is_same_v<T, SwapchainDesc>) {
          object->swapchain = desc;
        }
        return {};
      },
      info);
  if (!result)
    return std::unexpected(result.error());
  return object;
}

VoidResult NullBackend::Record(NativeEncoder &native, const Operation &op,
                               std::span<NativeObject *const> objects) {
  auto &encoder = static_cast<NullEncoder &>(native);
  /* Vulkan's guaranteed per-dimension dispatch limit and a common binding limit. */
  if (const auto *dispatch = std::get_if<DispatchOp>(&op))
    if (dispatch->x > 65535u || dispatch->y > 65535u || dispatch->z > 65535u)
      return Invalid("Null dispatch exceeds device limits");
  if (const auto *vertex = std::get_if<VertexOp>(&op))
    if (vertex->slot >= 32u)
      return Invalid("Invalid null vertex binding slot");
  if (const auto *fill = std::get_if<FillBufferOp>(&op)) {
    auto &target = static_cast<NullObject &>(*objects[0]);
    if (fill->offset > target.data.size())
      return Invalid("Null buffer fill range out of bounds");
    const u64 size =
        fill->size == WholeSize ? (target.data.size() - fill->offset) & ~u64{3} : fill->size;
    if (!InRange(target.data.size(), fill->offset, size))
      return Invalid("Null buffer fill range out of bounds");
    encoder.copies.push_back(
        {nullptr, target.data.data() + fill->offset, 0, 0, 0, 0, 1, 1, size, fill->value});
  } else if (const auto *copy = std::get_if<BufferCopy>(&op)) {
    auto &source = static_cast<NullObject &>(*objects[0]);
    auto &destination = static_cast<NullObject &>(*objects[1]);
    if (!InRange(source.data.size(), copy->source_offset, copy->size) ||
        !InRange(destination.data.size(), copy->destination_offset, copy->size))
      return Invalid("Null buffer copy range out of bounds");
    encoder.copies.push_back({source.data.data() + copy->source_offset,
                              destination.data.data() + copy->destination_offset, 0, 0, 0, 0, 1, 1,
                              copy->size});
  } else if (const auto *copy_texture = std::get_if<CopyTextureOp>(&op)) {
    auto &source = static_cast<NullObject &>(*objects[0]);
    auto &destination = static_cast<NullObject &>(*objects[1]);
    const auto block = Footprint(source.texture.format, copy_texture->source.aspect);
    Surface src{};
    Surface dst{};
    if (!ValidRegion(source.texture, copy_texture->source) ||
        !ValidRegion(destination.texture, copy_texture->destination) ||
        !TryRegionSurface(source, copy_texture->source, src) ||
        !TryRegionSurface(destination, copy_texture->destination, dst))
      return Invalid("Null texture copy region out of bounds");
    const u64 rows = Blocks(copy_texture->source.height, block.height);
    const u64 bytes = Blocks(copy_texture->source.width, block.width) * block.bytes;
    if (!SurfaceFits(src, rows, copy_texture->source.depth, bytes) ||
        !SurfaceFits(dst, rows, copy_texture->source.depth, bytes))
      return Invalid("Null texture copy exceeds storage bounds");
    encoder.copies.push_back({src.data.data(), dst.data.data(), src.row, dst.row, src.slice,
                              dst.slice, rows, copy_texture->source.depth, bytes});
  } else if (const auto *copy_image = std::get_if<CopyBufferTextureOp>(&op)) {
    auto &buffer = static_cast<NullObject &>(*objects[0]);
    auto &texture = static_cast<NullObject &>(*objects[1]);
    const auto &region = copy_image->region.texture;
    const auto block = Footprint(texture.texture.format, region.aspect);
    Surface image{};
    if (!ValidRegion(texture.texture, region) || !block.bytes || !block.width || !block.height ||
        copy_image->region.buffer_offset > buffer.data.size() ||
        !TryRegionSurface(texture, region, image))
      return Invalid("Null buffer-texture copy region out of bounds");
    const u64 row = Blocks(region.width, block.width) * block.bytes;
    const u64 rows = Blocks(region.height, block.height);
    const u64 linear_row = copy_image->region.row_pitch ? copy_image->region.row_pitch : row;
    u64 linear_slice = copy_image->region.slice_pitch;
    if (!linear_slice) {
      linear_slice = linear_row;
      if (!Multiply(linear_slice, rows))
        return Invalid("Null buffer-texture copy pitch overflow");
    }
    const Surface linear{buffer.data.subspan(static_cast<size_t>(copy_image->region.buffer_offset)),
                         linear_row, linear_slice};
    if (!SurfaceFits(linear, rows, region.depth, row) ||
        !SurfaceFits(image, rows, region.depth, row))
      return Invalid("Null buffer-texture copy exceeds storage bounds");
    const auto &src = copy_image->to_texture ? linear : image;
    const auto &dst = copy_image->to_texture ? image : linear;
    encoder.copies.push_back({src.data.data(), dst.data.data(), src.row, dst.row, src.slice,
                              dst.slice, rows, region.depth, row});
  }
  return {};
}

VoidResult NullBackend::Submit(QueueType queue, NativeEncoder *native, u64 value,
                               std::span<const NativeWait> waits, NativeObject *wsi) {
  if (native) {
    NativeEncoder *single[1] = {native};
    return SubmitBatch(queue, single, value, waits, wsi);
  }
  return SubmitBatch(queue, {}, value, waits, wsi);
}

VoidResult NullBackend::SubmitBatch(QueueType queue, std::span<NativeEncoder *const> encoders,
                                    u64 value, std::span<const NativeWait>, NativeObject *) {
  for (NativeEncoder *native : encoders) {
    if (!native)
      continue;
    for (const auto &copy : static_cast<NullEncoder *>(native)->copies) {
      if (!copy.source) {
        for (u64 at = 0; at + sizeof(u32) <= copy.bytes; at += sizeof(u32))
          std::memcpy(copy.destination + at, &copy.fill_value, sizeof(u32));
        continue;
      }
      for (u64 z = 0; z < copy.slices; ++z)
        for (u64 y = 0; y < copy.rows; ++y)
          std::memmove(copy.destination + z * copy.destination_slice + y * copy.destination_row,
                       copy.source + z * copy.source_slice + y * copy.source_row,
                       static_cast<size_t>(copy.bytes));
    }
  }
  completed_[QueueIndex(queue)].store(value);
  return {};
}

Result<NativeAcquisition> NullBackend::Acquire(NativeObject &native, u64) {
  auto &swapchain = static_cast<NullObject &>(native);
  TextureDesc desc{.format = Format::R8G8B8A8_UNORM,
                   .width = swapchain.swapchain.width,
                   .height = swapchain.swapchain.height,
                   .usage = TextureUsage::ColorAttachment | TextureUsage::TransferSource};
  std::unique_ptr<NativeObject> image;
  while (!swapchain.recycled_images.empty()) {
    auto candidate = std::move(swapchain.recycled_images.back());
    swapchain.recycled_images.pop_back();
    const auto &td = static_cast<NullObject &>(*candidate).texture;
    if (td.width == desc.width && td.height == desc.height && td.format == desc.format) {
      image = std::move(candidate);
      break;
    }
  }
  if (!image) {
    auto created = CreateObject(desc, {}, 0);
    if (!created)
      return std::unexpected(created.error());
    image = std::move(*created);
  }
  swapchain.acquired = true;
  return NativeAcquisition{std::move(image), desc, SwapchainStatus::Ready};
}
} /* namespace */

Result<std::unique_ptr<Backend>> CreateBackend(const DeviceDesc &) {
  return std::make_unique<NullBackend>();
}

VoidResult RecordSetStencilReference(NativeEncoder &, u32) { return {}; }

VoidResult RecordSetBlendConstants(NativeEncoder &, const f32[4]) { return {}; }
} /* namespace mosaic::rhi::detail */
