#include <mosaic/gfx/render_context.hpp>

#include <algorithm>
#include <unordered_set>
#include <utility>

#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/platform/platform.hpp>

#include "gfx_log.hpp"

namespace mosaic::gfx {

namespace {

[[nodiscard]] bool IsDepthFormat(rhi::Format fmt) noexcept {
  return fmt == rhi::Format::D16_UNORM || fmt == rhi::Format::D24_UNORM_S8_UINT ||
         fmt == rhi::Format::D32_FLOAT || fmt == rhi::Format::D32_FLOAT_S8_UINT;
}

[[nodiscard]] bool HasStencilFormat(rhi::Format fmt) noexcept {
  return fmt == rhi::Format::D24_UNORM_S8_UINT || fmt == rhi::Format::D32_FLOAT_S8_UINT;
}

[[nodiscard]] bool HasUsage(rhi::TextureUsage u, rhi::TextureUsage flag) noexcept {
  return (static_cast<u32>(u) & static_cast<u32>(flag)) != 0u;
}

[[nodiscard]] rhi::TextureUsage ResolveUsage(rhi::Format format, rhi::TextureUsage usage,
                                             u32 samples) noexcept {
  if (usage != rhi::TextureUsage::None) {
    return usage;
  }
  usage = IsDepthFormat(format) ? rhi::TextureUsage::DepthStencilAttachment
                                : rhi::TextureUsage::ColorAttachment;
  return samples == 1u ? usage | rhi::TextureUsage::Sampled : usage;
}

[[nodiscard]] rhi::AccessFlags DeduceWriteAccess(rhi::ImageLayout layout) noexcept {
  switch (layout) {
  case rhi::ImageLayout::ColorAttachment:
    return rhi::AccessFlags::ColorWrite;
  case rhi::ImageLayout::DepthStencilAttachment:
    return rhi::AccessFlags::DepthStencilWrite;
  case rhi::ImageLayout::General:
    return rhi::AccessFlags::ShaderWrite;
  case rhi::ImageLayout::TransferDestination:
    return rhi::AccessFlags::TransferWrite;
  case rhi::ImageLayout::Present:
  default:
    return rhi::AccessFlags::None;
  }
}

} /* namespace */

TargetPool::TargetPool(TargetPool &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)), entries_(std::move(other.entries_)),
      heaps_(std::move(other.heaps_)), placed_(std::move(other.placed_)) {
  other.entries_.clear();
  other.heaps_.clear();
  other.placed_.clear();
}

TargetPool &TargetPool::operator=(TargetPool &&other) noexcept {
  if (this != &other) {
    DestroyAll();
    device_ = std::exchange(other.device_, nullptr);
    entries_ = std::move(other.entries_);
    heaps_ = std::move(other.heaps_);
    placed_ = std::move(other.placed_);
    other.entries_.clear();
    other.heaps_.clear();
    other.placed_.clear();
  }
  return *this;
}

TargetPool::~TargetPool() noexcept { DestroyAll(); }

TargetPool::Entry *TargetPool::FindEntry(std::string_view name) noexcept {
  const auto it = std::ranges::find(entries_, name, &Entry::name);
  return it != entries_.end() ? &*it : nullptr;
}

const TargetPool::Entry *TargetPool::FindEntry(std::string_view name) const noexcept {
  const auto it = std::ranges::find(entries_, name, &Entry::name);
  return it != entries_.end() ? &*it : nullptr;
}

VoidResult TargetPool::Create(rhi::RhiDevice &device, std::string_view name,
                              const rhi::TextureDesc &desc, rhi::Placement placement) {
  auto requirements = device.GetTextureMemoryRequirements(desc);
  if (!requirements) {
    return std::unexpected(requirements.error());
  }
  auto texture =
      placement.heap ? device.CreatePlacedTexture(desc, placement) : device.CreateTexture(desc);
  if (!texture) {
    return std::unexpected(texture.error());
  }

  PooledTarget created{};
  created.texture = *texture;
  created.format = desc.format;
  created.width = desc.width;
  created.height = desc.height;
  created.samples = desc.samples;
  created.usage = desc.usage;

  if (HasUsage(desc.usage, rhi::TextureUsage::Sampled)) {
    auto slot = device.GetBindlessIndex(created.texture, rhi::DescriptorTable::SampledImage);
    if (!slot) {
      (void)device.Destroy(created.texture);
      return std::unexpected(slot.error());
    }
    created.bindless_slot = *slot;
  }
  if (HasUsage(desc.usage, rhi::TextureUsage::Storage)) {
    auto slot = device.GetBindlessIndex(created.texture, rhi::DescriptorTable::StorageImage);
    if (!slot) {
      (void)device.Destroy(created.texture);
      return std::unexpected(slot.error());
    }
    created.storage_slot = *slot;
  }

  device_ = &device;
  Entry *entry = FindEntry(name);
  if (entry == nullptr) {
    entries_.push_back(Entry{.name = std::string(name)});
    entry = &entries_.back();
  } else if (entry->target.texture) {
    (void)device.Destroy(entry->target.texture);
    if (entry->placement.heap) {
      placed_.clear();
    }
  }
  entry->target = created;
  entry->bytes = requirements->size;
  entry->placement = placement;
  entry->layout = rhi::ImageLayout::Undefined;
  return {};
}

Result<PooledTarget> TargetPool::GetOrCreateTarget(rhi::RhiDevice &device, std::string_view name,
                                                   rhi::Format format, u32 width, u32 height,
                                                   rhi::TextureUsage usage, u32 samples) {
  if (name.empty() || format == rhi::Format::UNKNOWN || width == 0u || height == 0u) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "TargetPool::GetOrCreateTarget requires non-empty name, valid "
                                 "format, and non-zero dimensions."});
  }

  const u32 safe_samples = std::max(samples, 1u);
  const rhi::TextureUsage resolved_usage = ResolveUsage(format, usage, safe_samples);
  if (const Entry *entry = FindEntry(name); entry != nullptr && !entry->placement.heap) {
    const PooledTarget &cur = entry->target;
    if (cur.texture && cur.format == format && cur.width == width && cur.height == height &&
        cur.samples == safe_samples && cur.usage == resolved_usage) {
      return cur;
    }
  }

  rhi::TextureDesc desc{};
  desc.format = format;
  desc.width = width;
  desc.height = height;
  desc.samples = safe_samples;
  desc.usage = resolved_usage;
  desc.debug_name = name;
  if (auto r = Create(device, name, desc, {}); !r) {
    return std::unexpected(r.error());
  }
  return FindEntry(name)->target;
}

VoidResult TargetPool::PlaceTransient(rhi::RhiDevice &device,
                                      std::vector<TransientTargetRequest> requests) {
  if (requests.empty()) {
    return {};
  }
  std::ranges::sort(requests, {}, &TransientTargetRequest::name);
  if (requests == placed_) {
    return {};
  }

  /* Heaps are never reused across layouts: frames in flight may still read the old one. */
  std::erase_if(entries_, [&device](const Entry &entry) {
    if (!entry.placement.heap) {
      return false;
    }
    (void)device.Destroy(entry.target.texture);
    return true;
  });
  for (const Heap &heap : heaps_) {
    (void)device.Destroy(heap.handle);
  }
  heaps_.clear();
  placed_.clear();

  /* One heap per memory kind, one region of it per alias slot. */
  struct Group {
    rhi::TransientHeapDesc desc{};
    rhi::MemoryHeapHandle heap{};
  };
  struct Region {
    size_t group = 0u;
    u32 slot = 0u;
    u64 offset = 0u;
  };
  constexpr size_t kNoRegion = ~size_t{0};
  std::vector<Group> groups;
  std::vector<Region> regions;
  std::vector<size_t> region_of(requests.size(), kNoRegion);
  std::vector<rhi::TextureDesc> descs(requests.size());
  for (size_t i = 0u; i < requests.size(); ++i) {
    const TransientTargetRequest &request = requests[i];
    rhi::TextureDesc &desc = descs[i];
    desc.format = request.format;
    desc.width = request.width;
    desc.height = request.height;
    desc.samples = request.samples;
    desc.usage = request.usage;
    desc.debug_name = request.name;
    auto need = device.GetTextureMemoryRequirements(desc);
    if (!need) {
      return std::unexpected(need.error());
    }
    if (need->requires_dedicated) {
      continue;
    }
    size_t g = 0u;
    while (g < groups.size() && (groups[g].desc.heap_kind != need->heap_kind ||
                                 groups[g].desc.memory_types != need->memory_types)) {
      ++g;
    }
    if (g == groups.size()) {
      groups.push_back(
          {.desc = {.memory_types = need->memory_types, .heap_kind = need->heap_kind}});
    }
    size_t r = 0u;
    while (r < regions.size() && (regions[r].group != g || regions[r].slot != request.alias_slot)) {
      ++r;
    }
    if (r == regions.size()) {
      /* Occupants of one slot have equal descriptors, hence equal requirements. */
      rhi::TransientHeapDesc &heap = groups[g].desc;
      const u64 align = std::max<u64>(need->alignment, 1u);
      const u64 offset = (heap.size + align - 1u) / align * align;
      regions.push_back({.group = g, .slot = request.alias_slot, .offset = offset});
      heap.size = offset + need->size;
      heap.alignment = std::max(heap.alignment, align);
    }
    region_of[i] = r;
  }

  for (Group &group : groups) {
    if (auto heap = device.CreateTransientHeap(group.desc); heap) {
      group.heap = *heap;
      heaps_.push_back({.handle = *heap, .size = group.desc.size});
    } else {
      MOSAIC_LOG_WARN(logcat::LogRender,
                      "Transient heap of {} bytes failed, using dedicated targets: {}",
                      group.desc.size, heap.error().message);
    }
  }

  for (size_t i = 0u; i < requests.size(); ++i) {
    rhi::Placement placement{};
    if (region_of[i] != kNoRegion) {
      const Region &region = regions[region_of[i]];
      placement = {groups[region.group].heap, region.offset};
    }
    if (placement.heap) {
      auto placed = Create(device, requests[i].name, descs[i], placement);
      if (placed) {
        continue;
      }
      MOSAIC_LOG_WARN(logcat::LogRender,
                      "Placing target '{}' failed, using a dedicated texture: {}", requests[i].name,
                      placed.error().message);
    }
    MOSAIC_TRY(Create(device, requests[i].name, descs[i], {}));
  }
  ReleaseUnusedHeaps(device);
  placed_ = std::move(requests);
  MOSAIC_LOG_INFO(logcat::LogRender, "Render targets: {} bytes, {} without aliasing",
                  EstimatedBytes(), UnaliasedBytes());
  return {};
}

void TargetPool::ReleaseUnusedHeaps(rhi::RhiDevice &device) noexcept {
  std::erase_if(heaps_, [this, &device](const Heap &heap) {
    for (const Entry &entry : entries_) {
      if (entry.placement.heap == heap.handle) {
        return false;
      }
    }
    (void)device.Destroy(heap.handle);
    return true;
  });
}

const PooledTarget *TargetPool::Find(std::string_view name) const noexcept {
  const Entry *entry = FindEntry(name);
  return entry != nullptr ? &entry->target : nullptr;
}

std::optional<rhi::Placement> TargetPool::PlacementOf(std::string_view name) const noexcept {
  const Entry *entry = FindEntry(name);
  if (entry == nullptr || !entry->placement.heap) {
    return std::nullopt;
  }
  return entry->placement;
}

u64 TargetPool::EstimatedBytes() const noexcept {
  u64 total = 0ull;
  for (const Heap &heap : heaps_) {
    total += heap.size;
  }
  for (const Entry &entry : entries_) {
    if (!entry.placement.heap) {
      total += entry.bytes;
    }
  }
  return total;
}

u64 TargetPool::UnaliasedBytes() const noexcept {
  u64 total = 0ull;
  for (const Entry &entry : entries_) {
    total += entry.bytes;
  }
  return total;
}

rhi::ImageLayout TargetPool::Layout(std::string_view name) const noexcept {
  const Entry *entry = FindEntry(name);
  return entry != nullptr ? entry->layout : rhi::ImageLayout::Undefined;
}

void TargetPool::SetLayout(std::string_view name, rhi::ImageLayout layout) noexcept {
  if (Entry *entry = FindEntry(name); entry != nullptr) {
    entry->layout = layout;
  }
}

void TargetPool::DestroyAll(rhi::RhiDevice &device) noexcept {
  for (const Entry &entry : entries_) {
    if (entry.target.texture) {
      (void)device.Destroy(entry.target.texture);
    }
  }
  for (const Heap &heap : heaps_) {
    (void)device.Destroy(heap.handle);
  }
  entries_.clear();
  heaps_.clear();
  placed_.clear();
  device_ = nullptr;
}

void TargetPool::DestroyAll() noexcept {
  if (device_ != nullptr) {
    DestroyAll(*device_);
  } else {
    entries_.clear();
    heaps_.clear();
    placed_.clear();
  }
}

rhi::TextureHandle RenderPassCtx::Texture(GraphHandle handle) const noexcept {
  const auto *entry = frame_ != nullptr ? frame_->Entry(handle) : nullptr;
  return entry != nullptr ? entry->texture : rhi::TextureHandle{};
}

rhi::BufferHandle RenderPassCtx::Buffer(GraphHandle handle) const noexcept {
  return frame_ != nullptr ? frame_->Buffer(handle) : rhi::BufferHandle{};
}

u32 RenderPassCtx::BindlessSlot(GraphHandle handle) const noexcept {
  const auto *entry = frame_ != nullptr ? frame_->Entry(handle) : nullptr;
  return entry != nullptr ? entry->bindless_slot : 0u;
}

u32 RenderPassCtx::StorageSlot(GraphHandle handle) const noexcept {
  const auto *entry = frame_ != nullptr ? frame_->Entry(handle) : nullptr;
  return entry != nullptr ? entry->storage_slot : 0u;
}

rhi::Format RenderPassCtx::TextureFormat(GraphHandle handle) const noexcept {
  return frame_ != nullptr ? frame_->TextureFormat(handle) : rhi::Format::UNKNOWN;
}

PassBuilder &PassBuilder::Read(GraphHandle resource, rhi::ImageLayout layout,
                               rhi::PipelineStage stage, rhi::AccessFlags access) {
  if (owner_ != nullptr && resource.IsValid() && pass_index_ < owner_->passes_.size()) {
    owner_->passes_[pass_index_].desc.reads.push_back(gfx::ResourceUsage{
        .resource_id = resource.id,
        .access = access,
        .layout = layout,
        .stage = stage,
    });
  }
  return *this;
}

PassBuilder &PassBuilder::ReadBuffer(GraphHandle resource, rhi::PipelineStage stage,
                                     rhi::AccessFlags access) {
  if (owner_ != nullptr && resource.IsValid() && pass_index_ < owner_->passes_.size()) {
    owner_->passes_[pass_index_].desc.reads.push_back(gfx::ResourceUsage{
        .resource_id = resource.id,
        .access = access,
        .layout = rhi::ImageLayout::Undefined,
        .stage = stage,
    });
  }
  return *this;
}

PassBuilder &PassBuilder::Write(GraphHandle resource, rhi::ImageLayout layout,
                                rhi::PipelineStage stage, rhi::AccessFlags access) {
  if (owner_ != nullptr && resource.IsValid() && pass_index_ < owner_->passes_.size()) {
    const rhi::AccessFlags resolved_access =
        (access == rhi::AccessFlags::None) ? DeduceWriteAccess(layout) : access;
    owner_->passes_[pass_index_].desc.writes.push_back(gfx::ResourceUsage{
        .resource_id = resource.id,
        .access = resolved_access,
        .layout = layout,
        .stage = stage,
    });
  }
  return *this;
}

PassBuilder &PassBuilder::WriteBuffer(GraphHandle resource, rhi::PipelineStage stage,
                                      rhi::AccessFlags access) {
  if (owner_ != nullptr && resource.IsValid() && pass_index_ < owner_->passes_.size()) {
    owner_->passes_[pass_index_].desc.writes.push_back(gfx::ResourceUsage{
        .resource_id = resource.id,
        .access = access,
        .layout = rhi::ImageLayout::Undefined,
        .stage = stage,
    });
  }
  return *this;
}

PassBuilder &PassBuilder::After(std::string_view pass_name) {
  if (owner_ != nullptr && !pass_name.empty() && pass_index_ < owner_->passes_.size()) {
    owner_->passes_[pass_index_].desc.after_passes.emplace_back(pass_name);
  }
  return *this;
}

PassBuilder &PassBuilder::SideEffect(bool enabled) {
  if (owner_ != nullptr && pass_index_ < owner_->passes_.size()) {
    owner_->passes_[pass_index_].desc.side_effect = enabled;
  }
  return *this;
}

void PassBuilder::Execute(std::function<VoidResult(RenderPassCtx &)> fn) {
  if (owner_ != nullptr && pass_index_ < owner_->passes_.size()) {
    owner_->passes_[pass_index_].callback = std::move(fn);
  }
}

FrameBuilder::FrameBuilder(FrameBuilder &&other) noexcept
    : ctx_(std::exchange(other.ctx_, nullptr)), device_(std::exchange(other.device_, nullptr)),
      encoder_(std::move(other.encoder_)), acquisition_(other.acquisition_),
      has_acquisition_(std::exchange(other.has_acquisition_, false)),
      skipped_(std::exchange(other.skipped_, true)), resized_(std::exchange(other.resized_, false)),
      ended_(std::exchange(other.ended_, true)), width_(std::exchange(other.width_, 0u)),
      height_(std::exchange(other.height_, 0u)), view_(std::exchange(other.view_, View{})),
      frame_index_(std::exchange(other.frame_index_, 0u)),
      swapchain_format_(std::exchange(other.swapchain_format_, rhi::Format::UNKNOWN)),
      swapchain_handle_(std::exchange(other.swapchain_handle_, GraphHandle{})),
      resources_(std::move(other.resources_)), passes_(std::move(other.passes_)),
      on_submitted_(std::move(other.on_submitted_)), first_error_(std::move(other.first_error_)) {}

FrameBuilder &FrameBuilder::operator=(FrameBuilder &&other) noexcept {
  if (this != &other) {
    if (device_ != nullptr && has_acquisition_ && !ended_) {
      (void)device_->ReleaseAcquiredImage(acquisition_);
    }
    ctx_ = std::exchange(other.ctx_, nullptr);
    device_ = std::exchange(other.device_, nullptr);
    encoder_ = std::move(other.encoder_);
    acquisition_ = other.acquisition_;
    has_acquisition_ = std::exchange(other.has_acquisition_, false);
    skipped_ = std::exchange(other.skipped_, true);
    resized_ = std::exchange(other.resized_, false);
    ended_ = std::exchange(other.ended_, true);
    width_ = std::exchange(other.width_, 0u);
    height_ = std::exchange(other.height_, 0u);
    view_ = std::exchange(other.view_, View{});
    frame_index_ = std::exchange(other.frame_index_, 0u);
    swapchain_format_ = std::exchange(other.swapchain_format_, rhi::Format::UNKNOWN);
    swapchain_handle_ = std::exchange(other.swapchain_handle_, GraphHandle{});
    resources_ = std::move(other.resources_);
    passes_ = std::move(other.passes_);
    on_submitted_ = std::move(other.on_submitted_);
    first_error_ = std::move(other.first_error_);
  }
  return *this;
}

FrameBuilder::~FrameBuilder() {
  if (device_ != nullptr && has_acquisition_ && !ended_) {
    (void)device_->ReleaseAcquiredImage(acquisition_);
  }
}

void FrameBuilder::Fail(Error error) {
  if (first_error_) {
    first_error_ = std::unexpected(std::move(error));
  }
}

void FrameBuilder::OnSubmitted(std::function<void(rhi::TimelinePoint)> fn) {
  if (!skipped_ && !ended_ && fn) {
    on_submitted_.push_back(std::move(fn));
  }
}

u32 FrameBuilder::SampleCount(GraphHandle handle) const noexcept {
  if (!handle.IsValid() || handle.id >= resources_.size()) {
    return 1u;
  }
  return resources_[handle.id].samples;
}

std::array<u32, 2> FrameBuilder::Extent(GraphHandle handle) const noexcept {
  if (!handle.IsValid() || handle.id >= resources_.size()) {
    return {0u, 0u};
  }
  return {resources_[handle.id].width, resources_[handle.id].height};
}

FrameBuilder::ViewScope FrameBuilder::BeginView(std::string_view prefix, u32 width, u32 height) {
  View view{
      .prefix = view_.prefix + std::string(prefix),
      .width = width > 0u ? width : view_.width,
      .height = height > 0u ? height : view_.height,
  };
  return ViewScope(*this, std::exchange(view_, std::move(view)));
}

GraphHandle FrameBuilder::ImportSwapchain() {
  if (swapchain_handle_.IsValid()) {
    return swapchain_handle_;
  }
  if (!has_acquisition_ || !acquisition_.image || ctx_ == nullptr) {
    Fail(Error{ErrorCategory::InvalidArgument,
               "FrameBuilder::ImportSwapchain called without an active swapchain."});
    return {};
  }
  /* The backbuffer belongs to the frame, whichever view asks for it first. */
  const ViewScope no_view(*this, std::exchange(view_, View{}));
  swapchain_handle_ = ImportTexture("SwapchainBackbuffer", acquisition_.image, swapchain_format_,
                                    width_, height_, 0u, 0u, true);
  return swapchain_handle_;
}

GraphHandle FrameBuilder::Target(std::string_view name, rhi::Format format, u32 width, u32 height,
                                 rhi::TextureUsage usage, u32 samples) {
  return AddTarget(name, format, width, height, usage, samples, false);
}

GraphHandle FrameBuilder::HistoryTarget(std::string_view name, rhi::Format format, u32 width,
                                        u32 height, rhi::TextureUsage usage, u32 samples) {
  return AddTarget(name, format, width, height, usage, samples, true);
}

GraphHandle FrameBuilder::AddTarget(std::string_view base_name, rhi::Format format, u32 width,
                                    u32 height, rhi::TextureUsage usage, u32 samples,
                                    bool history) {
  if (ctx_ == nullptr || device_ == nullptr) {
    Fail(Error{ErrorCategory::InvalidArgument, "FrameBuilder::Target called on inactive frame."});
    return {};
  }
  const u32 target_w = (width > 0u) ? width : Width();
  const u32 target_h = (height > 0u) ? height : Height();
  if (base_name.empty() || format == rhi::Format::UNKNOWN || target_w == 0u || target_h == 0u) {
    Fail(Error{ErrorCategory::InvalidArgument,
               "FrameBuilder::Target requires non-empty name, valid format, and non-zero "
               "dimensions."});
    return {};
  }
  const std::string name = view_.prefix + std::string(base_name);
  const u32 safe_samples = std::max(samples, 1u);
  const rhi::TextureUsage resolved = ResolveUsage(format, usage, safe_samples);

  for (u32 i = 0u; i < static_cast<u32>(resources_.size()); ++i) {
    const ResourceEntry &other = resources_[i];
    if (!other.pooled || other.name != name) {
      continue;
    }
    if (other.format == format && other.width == target_w && other.height == target_h &&
        other.samples == safe_samples && other.usage == resolved && other.history == history) {
      return GraphHandle{i};
    }
    Fail(Error{ErrorCategory::InvalidArgument,
               "FrameBuilder::Target declared twice with different parameters: " + name});
    return {};
  }

  ResourceEntry entry{
      .kind = rhi::ResourceKind::Texture,
      .format = format,
      .width = target_w,
      .height = target_h,
      .samples = safe_samples,
      .is_depth = IsDepthFormat(format),
      .has_stencil = HasStencilFormat(format),
      .pooled = true,
      .history = history,
      .name = name,
      .usage = resolved,
  };
  if (history) {
    if (auto r = Dedicate(entry); !r) {
      Fail(r.error());
      return {};
    }
  }
  const u32 id = ctx_->frame_graph_.AddResource(gfx::GraphResourceDesc{
      .name = name,
      .kind = rhi::ResourceKind::Texture,
      .is_external = history,
      .width = target_w,
      .height = target_h,
      .format = format,
      .usage = resolved,
      .samples = safe_samples,
      .dedicated = !ctx_->alias_targets_,
      .initial_layout = history ? ctx_->target_pool_.Layout(name) : rhi::ImageLayout::Undefined,
  });
  if (id >= resources_.size()) {
    resources_.resize(static_cast<size_t>(id) + 1u);
  }
  resources_[id] = std::move(entry);
  return GraphHandle{id};
}

VoidResult FrameBuilder::Dedicate(ResourceEntry &entry) {
  auto target = ctx_->target_pool_.GetOrCreateTarget(
      *device_, entry.name, entry.format, entry.width, entry.height, entry.usage, entry.samples);
  if (!target) {
    return std::unexpected(target.error());
  }
  entry.texture = target->texture;
  entry.bindless_slot = target->bindless_slot;
  entry.storage_slot = target->storage_slot;
  return {};
}

void FrameBuilder::Pin(GraphHandle handle) noexcept {
  if (ended_ || !handle.IsValid() || handle.id >= resources_.size()) {
    return;
  }
  ResourceEntry &entry = resources_[handle.id];
  if (!entry.pooled || entry.texture) {
    return;
  }
  ctx_->frame_graph_.SetDedicated(handle.id);
  if (auto r = Dedicate(entry); !r) {
    Fail(r.error());
  }
}

const FrameBuilder::ResourceEntry *FrameBuilder::Entry(GraphHandle handle) const noexcept {
  return handle.IsValid() && handle.id < resources_.size() ? &resources_[handle.id] : nullptr;
}

GraphHandle FrameBuilder::ImportTexture(std::string_view name, rhi::TextureHandle texture,
                                        rhi::Format format, u32 width, u32 height,
                                        u32 bindless_slot, u32 storage_slot, bool is_external) {
  if (ctx_ == nullptr) {
    Fail(Error{ErrorCategory::InvalidArgument,
               "FrameBuilder::ImportTexture called on inactive frame."});
    return {};
  }
  const bool is_depth = IsDepthFormat(format);
  const u32 id = ctx_->frame_graph_.AddResource(gfx::GraphResourceDesc{
      .name = view_.prefix + std::string(name),
      .kind = rhi::ResourceKind::Texture,
      .is_external = is_external,
      .width = std::max(width, 1u),
      .height = std::max(height, 1u),
      .format = format,
      .usage = is_depth ? (rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled)
                        : (rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled),
      .dedicated = true,
  });
  if (id >= resources_.size()) {
    resources_.resize(static_cast<size_t>(id) + 1u);
  }
  resources_[id] = ResourceEntry{
      .kind = rhi::ResourceKind::Texture,
      .texture = texture,
      .format = format,
      .width = width,
      .height = height,
      .bindless_slot = bindless_slot,
      .storage_slot = storage_slot,
      .is_depth = is_depth,
      .has_stencil = HasStencilFormat(format),
  };
  return GraphHandle{id};
}

GraphHandle FrameBuilder::ImportBuffer(std::string_view name, rhi::BufferHandle buffer,
                                       u64 size_bytes, bool is_indirect, bool is_external) {
  if (ctx_ == nullptr) {
    Fail(Error{ErrorCategory::InvalidArgument,
               "FrameBuilder::ImportBuffer called on inactive frame."});
    return {};
  }
  const u32 id = ctx_->frame_graph_.AddResource(gfx::GraphResourceDesc{
      .name = view_.prefix + std::string(name),
      .kind = rhi::ResourceKind::Buffer,
      .is_external = is_external,
      .buffer_bytes = std::max<u64>(size_bytes, 4ull),
      .dedicated = true,
  });
  if (id >= resources_.size()) {
    resources_.resize(static_cast<size_t>(id) + 1u);
  }
  resources_[id] = ResourceEntry{
      .kind = rhi::ResourceKind::Buffer,
      .buffer = buffer,
      .is_indirect = is_indirect,
  };
  return GraphHandle{id};
}

PassBuilder FrameBuilder::AddPass(std::string_view name, rhi::QueueType queue) {
  const size_t idx = passes_.size();
  PendingPass p{};
  p.desc.name = view_.prefix + std::string(name);
  p.desc.queue = queue;
  p.view = {.prefix = view_.prefix, .width = Width(), .height = Height()};
  passes_.push_back(std::move(p));
  return PassBuilder(this, idx);
}

rhi::TextureHandle FrameBuilder::Texture(GraphHandle handle) noexcept {
  Pin(handle);
  const ResourceEntry *entry = Entry(handle);
  return entry != nullptr ? entry->texture : rhi::TextureHandle{};
}

rhi::BufferHandle FrameBuilder::Buffer(GraphHandle handle) const noexcept {
  const ResourceEntry *entry = Entry(handle);
  return entry != nullptr ? entry->buffer : rhi::BufferHandle{};
}

u32 FrameBuilder::BindlessSlot(GraphHandle handle) noexcept {
  Pin(handle);
  const ResourceEntry *entry = Entry(handle);
  return entry != nullptr ? entry->bindless_slot : 0u;
}

u32 FrameBuilder::StorageSlot(GraphHandle handle) noexcept {
  Pin(handle);
  const ResourceEntry *entry = Entry(handle);
  return entry != nullptr ? entry->storage_slot : 0u;
}

rhi::Format FrameBuilder::TextureFormat(GraphHandle handle) const noexcept {
  if (!handle.IsValid() || handle.id >= resources_.size()) {
    return rhi::Format::UNKNOWN;
  }
  return resources_[handle.id].format;
}

RenderContext::RenderContext(RenderContext &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)), initialized_(other.initialized_),
      width_(other.width_), height_(other.height_),
      enable_gpu_profiler_(other.enable_gpu_profiler_), has_swapchain_(other.has_swapchain_),
      alias_targets_(other.alias_targets_), swapchain_desc_(other.swapchain_desc_),
      swapchain_(other.swapchain_), swapchain_format_(other.swapchain_format_),
      target_pool_(std::move(other.target_pool_)), frame_graph_(std::move(other.frame_graph_)),
      sink_(std::move(other.sink_)), debug_hooks_(other.debug_hooks_),
      frame_fences_(other.frame_fences_), frame_fence_valid_(other.frame_fence_valid_),
      last_submitted_point_(other.last_submitted_point_), frame_slot_(other.frame_slot_),
      frame_index_(other.frame_index_), last_gpu_timings_(std::move(other.last_gpu_timings_)),
      frame_timelines_(other.frame_timelines_), last_present_ms_(other.last_present_ms_) {
  other.ResetMovedFrom();
}

RenderContext &RenderContext::operator=(RenderContext &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    initialized_ = other.initialized_;
    width_ = other.width_;
    height_ = other.height_;
    enable_gpu_profiler_ = other.enable_gpu_profiler_;
    has_swapchain_ = other.has_swapchain_;
    alias_targets_ = other.alias_targets_;
    swapchain_desc_ = other.swapchain_desc_;
    swapchain_ = other.swapchain_;
    swapchain_format_ = other.swapchain_format_;
    target_pool_ = std::move(other.target_pool_);
    frame_graph_ = std::move(other.frame_graph_);
    sink_ = std::move(other.sink_);
    debug_hooks_ = other.debug_hooks_;
    frame_fences_ = other.frame_fences_;
    frame_fence_valid_ = other.frame_fence_valid_;
    last_submitted_point_ = other.last_submitted_point_;
    frame_slot_ = other.frame_slot_;
    frame_index_ = other.frame_index_;
    last_gpu_timings_ = std::move(other.last_gpu_timings_);
    frame_timelines_ = other.frame_timelines_;
    last_present_ms_ = other.last_present_ms_;
    other.ResetMovedFrom();
  }
  return *this;
}

RenderContext::~RenderContext() noexcept { Destroy(); }

void RenderContext::ResetMovedFrom() noexcept {
  device_ = nullptr;
  initialized_ = false;
  width_ = 0u;
  height_ = 0u;
  enable_gpu_profiler_ = true;
  has_swapchain_ = false;
  alias_targets_ = true;
  swapchain_desc_ = {};
  swapchain_ = rhi::SwapchainHandle{};
  swapchain_format_ = rhi::Format::UNKNOWN;
  debug_hooks_ = nullptr;
  frame_fences_ = {};
  frame_fence_valid_ = {};
  last_submitted_point_ = {};
  frame_slot_ = 0u;
  frame_index_ = 0u;
  last_gpu_timings_.clear();
  frame_timelines_ = {};
  last_present_ms_ = 0.0;
}

VoidResult RenderContext::Initialize(rhi::RhiDevice &device, const RenderContextConfig &cfg) {
  if (initialized_) {
    Destroy(device);
  }

  width_ = std::max(cfg.width, 1u);
  height_ = std::max(cfg.height, 1u);
  swapchain_desc_ = {.width = width_,
                     .height = height_,
                     .vsync = cfg.vsync,
                     .composite_alpha = cfg.composite_alpha,
                     .window = cfg.window};
  enable_gpu_profiler_ = cfg.enable_gpu_profiler;
  has_swapchain_ = cfg.create_swapchain;
  alias_targets_ = cfg.alias_targets;
  frame_graph_.SetConfig(cfg.frame_graph);

  if (has_swapchain_) {
    auto sw_res = device.CreateSwapchain(swapchain_desc_);
    if (!sw_res) {
      Destroy(device);
      return std::unexpected(sw_res.error());
    }
    swapchain_ = *sw_res;
    if (auto fmt_res = device.GetSwapchainFormat(swapchain_);
        fmt_res && *fmt_res != rhi::Format::UNKNOWN) {
      swapchain_format_ = *fmt_res;
    } else {
      swapchain_format_ = rhi::Format::B8G8R8A8_UNORM;
    }
  } else {
    swapchain_ = rhi::SwapchainHandle{};
    swapchain_format_ = rhi::Format::UNKNOWN;
  }

  device_ = &device;
  initialized_ = true;
  return {};
}

VoidResult RenderContext::Resize(rhi::RhiDevice &device, u32 width, u32 height) {
  if (!initialized_) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "RenderContext::Resize called before Initialize."});
  }

  WaitIdle(device);
  (void)device.CollectGarbage();

  width_ = width;
  height_ = height;
  if (width_ == 0u || height_ == 0u) {
    return {};
  }

  if (has_swapchain_ && swapchain_) {
    swapchain_desc_.width = width_;
    swapchain_desc_.height = height_;
    if (auto r = device.ResizeSwapchain(swapchain_, swapchain_desc_); !r) {
      return std::unexpected(r.error());
    }
    if (auto fmt = device.GetSwapchainFormat(swapchain_); fmt && *fmt != rhi::Format::UNKNOWN) {
      swapchain_format_ = *fmt;
    }
  }
  return {};
}

VoidResult RenderContext::SetVsync(rhi::RhiDevice &device, bool vsync) {
  if (!initialized_) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "RenderContext::SetVsync called before Initialize."});
  }
  if (swapchain_desc_.vsync == vsync) {
    return {};
  }
  swapchain_desc_.vsync = vsync;
  auto resized = Resize(device, width_, height_);
  if (!resized) {
    swapchain_desc_.vsync = !vsync;
  }
  return resized;
}

Result<FrameBuilder> RenderContext::BeginFrame(rhi::RhiDevice &device) {
  if (!initialized_) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "RenderContext::BeginFrame called before Initialize."});
  }

  FrameBuilder frame{};
  frame.ctx_ = this;
  frame.device_ = &device;
  frame.frame_index_ = frame_index_;
  frame.ended_ = false;

  if (width_ == 0u || height_ == 0u) {
    frame.skipped_ = true;
    frame.ended_ = true;
    return frame;
  }

  if (frame_fence_valid_[frame_slot_]) {
    if (auto w = device.Wait(frame_fences_[frame_slot_]); !w) {
      return std::unexpected(w.error());
    }
    frame_fence_valid_[frame_slot_] = false;
    (void)device.CollectGarbage();
  }

  if (has_swapchain_ && swapchain_) {
    auto acq = device.Acquire(swapchain_);
    if (!acq) {
      return std::unexpected(acq.error());
    }
    if (acq->status == rhi::SwapchainStatus::Timeout ||
        acq->status == rhi::SwapchainStatus::ZeroExtent) {
      frame.skipped_ = true;
      frame.ended_ = true;
      return frame;
    }
    if (acq->status == rhi::SwapchainStatus::OutOfDate) {
      if (auto r = Resize(device, width_, height_); !r) {
        if (r.error().message.find("zero extent") != std::string::npos) {
          frame.skipped_ = true;
          frame.ended_ = true;
          return frame;
        }
        return std::unexpected(r.error());
      }
      frame.skipped_ = true;
      frame.resized_ = true;
      frame.ended_ = true;
      return frame;
    }
    const u32 fb_w = (acq->width > 0u) ? acq->width : width_;
    const u32 fb_h = (acq->height > 0u) ? acq->height : height_;
    if (fb_w != width_ || fb_h != height_) {
      WaitIdle(device);
      (void)device.CollectGarbage();
      width_ = fb_w;
      height_ = fb_h;
      frame.resized_ = true;
    }
    if (acq->format != rhi::Format::UNKNOWN && swapchain_format_ != acq->format) {
      swapchain_format_ = acq->format;
    }
    frame.acquisition_ = *acq;
    frame.has_acquisition_ = true;
  }

  auto enc_res = device.BeginCommands(rhi::QueueType::Graphics);
  if (!enc_res) {
    if (frame.has_acquisition_) {
      (void)device.ReleaseAcquiredImage(frame.acquisition_);
      frame.has_acquisition_ = false;
    }
    return std::unexpected(enc_res.error());
  }

  frame.encoder_ = std::move(*enc_res);
  frame.skipped_ = false;
  frame.width_ = width_;
  frame.height_ = height_;
  frame.swapchain_format_ = swapchain_format_;
  frame_graph_.Reset();
  return frame;
}

VoidResult RenderContext::EndFrame(rhi::RhiDevice &device, FrameBuilder &frame,
                                   rhi::RenderDocHook *renderdoc) {
  if (!initialized_) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "RenderContext::EndFrame called before Initialize."});
  }
  if (frame.skipped_ || frame.ended_) {
    return {};
  }

  auto abort_frame = [&]() {
    if (frame.has_acquisition_) {
      (void)device.ReleaseAcquiredImage(frame.acquisition_);
      frame.has_acquisition_ = false;
    }
    frame.ended_ = true;
  };

  if (!frame.first_error_) {
    abort_frame();
    return frame.first_error_;
  }

  RenderPassCtx pass_ctx(device, *frame.encoder_, frame.width_, frame.height_, frame.frame_index_,
                         enable_gpu_profiler_, &frame);

  std::unordered_set<std::string> pass_names;
  for (const auto &pending : frame.passes_) {
    pass_names.insert(pending.desc.name);
  }

  std::vector<std::string> swapchain_writers;
  for (auto &pending : frame.passes_) {
    for (std::string &after : pending.desc.after_passes) {
      if (std::string own = pending.view.prefix + after; pass_names.contains(own)) {
        after = std::move(own);
      }
    }
    if (frame.swapchain_handle_.IsValid()) {
      for (const auto &w : pending.desc.writes) {
        if (w.resource_id == frame.swapchain_handle_.id) {
          swapchain_writers.push_back(pending.desc.name);
          break;
        }
      }
    }
    if (pending.callback) {
      auto cb = std::move(pending.callback);
      pending.desc.execute = [cb = std::move(cb), &pass_ctx, width = pending.view.width,
                              height = pending.view.height](gfx::PassContext &) -> VoidResult {
        pass_ctx.width = width;
        pass_ctx.height = height;
        return cb(pass_ctx);
      };
    }
    if (auto r = frame_graph_.AddPass(std::move(pending.desc)); !r) {
      abort_frame();
      return std::unexpected(r.error());
    }
  }

  if (frame.swapchain_handle_.IsValid()) {
    gfx::GraphPassDesc present_pass{};
    present_pass.name = "SwapchainPresent";
    present_pass.queue = rhi::QueueType::Graphics;
    present_pass.after_passes = std::move(swapchain_writers);
    present_pass.writes.push_back({
        .resource_id = frame.swapchain_handle_.id,
        .access = rhi::AccessFlags::None,
        .layout = rhi::ImageLayout::Present,
        .stage = rhi::PipelineStage::None,
    });
    present_pass.side_effect = true;
    if (auto r = frame_graph_.AddPass(std::move(present_pass)); !r) {
      abort_frame();
      return std::unexpected(r.error());
    }
  }

  if (auto cr = frame_graph_.Compile(); !cr) {
    abort_frame();
    return std::unexpected(cr.error());
  }

  if (auto r = ResolveTargets(device, frame); !r) {
    abort_frame();
    return std::unexpected(r.error());
  }

  sink_.Reset(&*frame.encoder_);
  for (u32 res_id = 0u; res_id < static_cast<u32>(frame.resources_.size()); ++res_id) {
    const FrameBuilder::ResourceEntry &entry = frame.resources_[res_id];
    if (entry.kind == rhi::ResourceKind::Texture && entry.texture) {
      sink_.BindTexture(res_id, entry.texture, entry.is_depth, entry.has_stencil);
    } else if (entry.kind == rhi::ResourceKind::Buffer && entry.buffer) {
      sink_.BindBuffer(res_id, entry.buffer, entry.is_indirect);
    }
  }

  gfx::PassContext fg_ctx{};
  fg_ctx.frame_index = frame.frame_index_;
  fg_ctx.viewport_width = frame.width_;
  fg_ctx.viewport_height = frame.height_;
  fg_ctx.rhi_sink = &sink_;

  /* Spans recording, submit, and present so the capture contains the frame's GPU work. */
  const rhi::ScopedFrameCapture capture(renderdoc);
  if (auto er = frame_graph_.Execute(fg_ctx, debug_hooks_); !er) {
    abort_frame();
    return std::unexpected(er.error());
  }

  rhi::SubmitDesc submit_desc{};
  if (frame.has_acquisition_) {
    submit_desc.acquisition = &frame.acquisition_;
  }
  auto pt_res = device.Submit(std::move(*frame.encoder_), submit_desc);
  if (!pt_res) {
    abort_frame();
    return std::unexpected(pt_res.error());
  }

  frame_fences_[frame_slot_] = *pt_res;
  frame_fence_valid_[frame_slot_] = true;
  last_submitted_point_ = *pt_res;
  frame_timelines_[frame_index_ % frame_timelines_.size()] = pt_res->value;
  last_present_ms_ = 0.0;
  for (u32 id = 0u; id < static_cast<u32>(frame.resources_.size()); ++id) {
    if (frame.resources_[id].history) {
      target_pool_.SetLayout(frame.resources_[id].name, frame_graph_.FinalLayout(id));
    }
  }

  for (const auto &callback : std::exchange(frame.on_submitted_, {})) {
    callback(*pt_res);
  }

  if (frame.has_acquisition_) {
    /* Suboptimal/OutOfDate need no action here: the next Acquire reports OutOfDate
     * (or ZeroExtent while minimized) and BeginFrame recreates or skips. */
    const u64 present_begin_ns = platform::GetTimeNS();
    auto pr = device.Present(frame.acquisition_);
    last_present_ms_ = static_cast<f64>(platform::GetTimeNS() - present_begin_ns) * 1e-6;
    frame.has_acquisition_ = false;
    if (!pr) {
      frame.ended_ = true;
      return std::unexpected(pr.error());
    }
  }

  frame.ended_ = true;
  frame_slot_ = (frame_slot_ + 1u) % kMaxFramesInFlight;
  ++frame_index_;

  if (enable_gpu_profiler_) {
    const auto timings = device.GetLastGpuTimings();
    last_gpu_timings_.assign(timings.begin(), timings.end());
  } else {
    last_gpu_timings_.clear();
  }

  return {};
}

std::optional<u64> RenderContext::LastGpuTimingsFrame() const noexcept {
  if (last_gpu_timings_.empty()) {
    return std::nullopt;
  }
  const u64 timeline = last_gpu_timings_.front().timeline;
  for (u64 age = 1u; age <= std::min<u64>(frame_index_, frame_timelines_.size()); ++age) {
    const u64 frame = frame_index_ - age;
    if (timeline != 0u && frame_timelines_[frame % frame_timelines_.size()] == timeline) {
      return frame;
    }
  }
  return std::nullopt;
}

VoidResult RenderContext::ResolveTargets(rhi::RhiDevice &device, FrameBuilder &frame) {
  std::vector<TransientTargetRequest> requests;
  std::vector<u32> ids;
  /* Targets no executed pass uses have no lifetime and get no memory. */
  for (const gfx::ResourceLifetime &lifetime : frame_graph_.Compiled().resource_lifetimes) {
    FrameBuilder::ResourceEntry &entry = frame.resources_[lifetime.resource_id];
    if (!entry.pooled || entry.texture) {
      continue;
    }
    if (!alias_targets_) {
      MOSAIC_TRY(frame.Dedicate(entry));
      continue;
    }
    requests.push_back({.name = entry.name,
                        .format = entry.format,
                        .width = entry.width,
                        .height = entry.height,
                        .samples = entry.samples,
                        .usage = entry.usage,
                        .alias_slot = lifetime.alias_slot});
    ids.push_back(lifetime.resource_id);
  }
  MOSAIC_TRY(target_pool_.PlaceTransient(device, std::move(requests)));
  for (const u32 id : ids) {
    FrameBuilder::ResourceEntry &entry = frame.resources_[id];
    if (const PooledTarget *target = target_pool_.Find(entry.name); target != nullptr) {
      entry.texture = target->texture;
      entry.bindless_slot = target->bindless_slot;
      entry.storage_slot = target->storage_slot;
    }
  }
  target_pool_.ReleaseUnusedHeaps(device);
  return {};
}

void RenderContext::WaitIdle(rhi::RhiDevice &device) {
  for (u32 slot = 0u; slot < kMaxFramesInFlight; ++slot) {
    if (frame_fence_valid_[slot]) {
      (void)device.Wait(frame_fences_[slot]);
      frame_fence_valid_[slot] = false;
    }
  }
}

void RenderContext::Destroy(rhi::RhiDevice &device) noexcept {
  WaitIdle(device);
  (void)device.CollectGarbage();

  target_pool_.DestroyAll(device);
  frame_graph_.Reset();
  sink_.Reset(nullptr);

  DestroyHandle(device, swapchain_);

  swapchain_format_ = rhi::Format::UNKNOWN;
  has_swapchain_ = false;
  width_ = 0u;
  height_ = 0u;
  frame_slot_ = 0u;
  frame_index_ = 0u;
  last_submitted_point_ = {};
  last_gpu_timings_.clear();
  frame_timelines_ = {};
  last_present_ms_ = 0.0;
  initialized_ = false;
  device_ = nullptr;
}

void RenderContext::Destroy() noexcept {
  if (device_ != nullptr) {
    Destroy(*device_);
  }
}

} /* namespace mosaic::gfx */
