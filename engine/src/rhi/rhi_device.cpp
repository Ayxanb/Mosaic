#include "rhi_log.hpp"
#include "rhi_validate.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <limits>
#include <string>

namespace mosaic::rhi::detail {

VoidResult RecordSetStencilReference(NativeEncoder &native, u32 ref);
VoidResult RecordSetBlendConstants(NativeEncoder &native, const f32 rgba[4]);

namespace {
std::atomic<u32> next_device{1};

bool Valid(const BufferDesc &desc) {
  return desc.size > 0 && desc.usage != BufferUsage::None &&
         (static_cast<u32>(desc.usage) & ~255u) == 0 && desc.memory <= MemoryAccess::Readback;
}
bool Valid(const TextureDesc &desc) {
  return desc.format > Format::UNKNOWN && desc.format < Format::COUNT && desc.width &&
         desc.height && desc.depth &&
         (!Has(desc.usage, TextureUsage::DepthStencilAttachment) || IsDepthFormat(desc.format)) &&
         (!Has(desc.usage, TextureUsage::ColorAttachment) || !IsDepthFormat(desc.format)) &&
         (desc.depth == 1 || !Has(desc.usage, TextureUsage::DepthStencilAttachment)) &&
         (desc.depth == 1 || !Has(desc.usage, TextureUsage::ColorAttachment)) &&
         desc.array_layers && desc.mip_levels &&
         desc.mip_levels <= u32(std::bit_width(std::max({desc.width, desc.height, desc.depth}))) &&
         std::has_single_bit(desc.samples) && desc.samples <= 64 &&
         (desc.samples == 1 || (desc.depth == 1 && desc.mip_levels == 1)) &&
         (desc.depth == 1 || desc.array_layers == 1) &&
         (!desc.cube || (desc.depth == 1 && desc.width == desc.height && desc.samples == 1 &&
                         desc.array_layers >= 6 && desc.array_layers % 6 == 0)) &&
         desc.usage != TextureUsage::None && (static_cast<u32>(desc.usage) & ~63u) == 0;
}
bool Fits(u64 length, u64 offset, u64 size) {
  return offset <= length && (size == WholeSize || size <= length - offset);
}
Result<TextureViewDesc> ResolveView(TextureViewDesc view, const TextureDesc &texture) {
  if (view.first_mip >= texture.mip_levels || view.first_layer >= texture.array_layers)
    return Invalid("Texture view starts outside the texture");
  if (view.mip_count == Remaining)
    view.mip_count = texture.mip_levels - view.first_mip;
  if (view.layer_count == Remaining)
    view.layer_count = texture.array_layers - view.first_layer;
  if (!MipRange(texture.mip_levels, view.first_mip, view.mip_count) ||
      !MipRange(texture.array_layers, view.first_layer, view.layer_count))
    return Invalid("Texture view range is outside the texture");
  const ImageAspect available = Aspects(texture.format);
  if (view.aspect == ImageAspect{})
    view.aspect = IsDepthFormat(texture.format) ? ImageAspect::Depth : ImageAspect::Color;
  if ((view.aspect != ImageAspect::Color && view.aspect != ImageAspect::Depth &&
       view.aspect != ImageAspect::Stencil) ||
      !Has(available, view.aspect))
    return Invalid("Texture view needs one aspect of the texture format");
  if ((!view.sampled && !view.storage) ||
      (view.sampled && !Has(texture.usage, TextureUsage::Sampled)) ||
      (view.storage && !Has(texture.usage, TextureUsage::Storage)))
    return Invalid("Texture view usage is not part of the texture usage");
  if (view.storage && (view.mip_count != 1 || view.aspect != ImageAspect::Color ||
                       texture.samples != 1 || view.cube))
    return Invalid("Storage views cover one mip of a single-sampled color texture");
  if (view.cube && (!texture.cube || view.layer_count != 6))
    return Invalid("Cube views cover six layers of a cube texture");
  return view;
}
} /* namespace */

/* Names what the application did not destroy before the device. */
void ReportLeaks(SlotTable &slots) {
  constexpr std::array<std::string_view, 9> kNames{"",          "buffer",      "texture",
                                                   "sampler",   "shader",      "pipeline",
                                                   "swapchain", "memory heap", "texture view"};
  std::array<u32, kNames.size()> counts{};
  for (u32 i = 0; i < slots.size(); ++i)
    if (slots[i].live.load(std::memory_order_relaxed) && !slots[i].wsi_image)
      ++counts[static_cast<size_t>(slots[i].kind)];
  std::string text;
  for (size_t kind = 1; kind < counts.size(); ++kind)
    if (counts[kind] != 0u)
      text += std::format("{}{} x {}", text.empty() ? "" : ", ", counts[kind], kNames[kind]);
  if (!text.empty())
    LOG_WARN(logcat::LogRhi, "The device is destroyed with resources still alive: {}", text);
}

DeviceState::~DeviceState() {
  ReportLeaks(slots);
  if (!lost.load(std::memory_order_acquire)) {
    for (const u32 index : swapchains) {
      auto &slot = slots[index];
      if (slot.acquisition)
        (void)Observe(backend->Release(*slot.native));
      if (lost.load(std::memory_order_acquire))
        break;
      (void)Observe(backend->RetireSwapchain(*slot.native));
    }
    if (!lost.load(std::memory_order_acquire))
      (void)Observe(backend->Drain());
  }
  if (lost.load(std::memory_order_acquire) && backend)
    backend->device_lost.store(true, std::memory_order_relaxed);
  commands.clear();
  const u32 slot_count = slots.size();
  /* Views go before the textures they were created from. */
  for (u32 i = 0; i < slot_count; ++i)
    if (slots[i].kind == ResourceKind::TextureView)
      slots[i].native.reset();
  for (u32 i = 0; i < slot_count; ++i) {
    auto &slot = slots[i];
    if (slot.kind != ResourceKind::MemoryHeap && slot.kind != ResourceKind::Swapchain)
      slot.native.reset();
  }
  for (u32 i = 0; i < slot_count; ++i)
    slots[i].native.reset();
}

Slot *DeviceState::Lookup(u64 bits, ResourceKind kind) {
  const u32 index = static_cast<u32>(bits) & SlotMask;
  if (bits == 0 || index >= slots.size() || u16(bits >> 44) != device ||
      ResourceKind(bits >> 60) != kind)
    return nullptr;
  auto &slot = slots[index];
  return slot.live.load(std::memory_order_acquire) && slot.kind == kind &&
                 slot.generation.load(std::memory_order_acquire) == ((bits >> 20) & GenerationMask)
             ? &slot
             : nullptr;
}

Result<u32> DeviceState::Allocate(ResourceKind kind, ResourceInfo info,
                                  std::unique_ptr<NativeObject> native, u32 parent, u64 heap_offset,
                                  u64 heap_size, bool publish_live) {
  if (free_head == InvalidIndex && slots.size() > SlotMask)
    return Failure("RHI handle pool exhausted");
  u32 index;
  if (free_head != InvalidIndex) {
    index = free_head;
    free_head = slots[index].next_free;
  } else {
    index = static_cast<u32>(slots.size());
    slots.emplace_back();
  }
  /* Preserve Slot::pins without overwriting so transient lock-free probes on
   * stale handles pair their fetch_add/fetch_sub cleanly without underflow. */
  auto &slot = slots[index];
  slot.native = std::move(native);
  slot.info = std::move(info);
  slot.last_use = {};
  slot.retire_through = 0;
  slot.parent = parent;
  slot.next_free = InvalidIndex;
  slot.kind = kind;
  slot.acquisition = 0;
  slot.image = InvalidIndex;
  slot.submitted = false;
  slot.wsi_image = false;
  slot.heap_offset = heap_offset;
  slot.heap_size = heap_size;
  slot.views.clear();
  if (parent != InvalidIndex)
    slots[parent].pins.fetch_add(1, std::memory_order_acq_rel);
  if (publish_live)
    slot.live.store(true, std::memory_order_seq_cst);
  return index;
}

VoidResult DeviceState::Retire(u32 index) {
  auto &slot = slots[index];
  if (slot.kind == ResourceKind::Texture) {
    const std::vector<u32> views = std::move(slot.views);
    slot.views.clear();
    for (const u32 view : views)
      (void)Retire(view);
  } else if (slot.kind == ResourceKind::TextureView) {
    std::erase(slots[slot.parent].views, index);
  }
  /* Stamp active queue timelines for bindless or untracked resources so
   * Collect() never frees live GPU objects or recycles bindless slots while
   * in-flight frames may still reference them. */
  if (slot.native) {
    bool has_bindless = slot.native->address != 0u;
    for (u32 desc_index : slot.native->descriptor) {
      if (desc_index != InvalidIndex) {
        has_bindless = true;
        break;
      }
    }
    /* Track the precise set of older recordings. Unrelated timeline signals
       cannot release them, and discarded encoders need no synthetic submit. */
    if (has_bindless && !recordings.empty())
      slot.retire_through = recordings.back();
    for (size_t q = 0; q < QueueCount; ++q) {
      if (slot.kind == ResourceKind::Swapchain && q != QueueIndex(QueueType::Graphics))
        continue;
      if (backend && backend->canonical[q] != QueueType(q))
        continue;
      if (has_bindless || slot.last_use[q] == 0)
        slot.last_use[q] = std::max(slot.last_use[q], issued[q]);
    }
  }
  slot.live.store(false, std::memory_order_seq_cst);
  retired.push_back(index);
  return {};
}

VoidResult DeviceState::Collect() {
  if (lost.load(std::memory_order_acquire))
    return Lost();
  for (size_t i = 0; i < QueueCount; ++i) {
    if (backend->canonical[i] != QueueType(i) || complete[i] == issued[i])
      continue;
    const auto value = Observe(backend->Query(QueueType(i)));
    if (!value)
      return std::unexpected(value.error());
    if (*value == U64_MAX || *value > submitting[i]) {
      MarkLost();
      return Lost();
    }
    complete[i] = *value;
  }
  for (size_t i = 0; i < commands.size();) {
    if (complete[QueueIndex(commands[i].point.queue)] >= commands[i].point.value) {
      commands[i] = std::move(commands.back());
      commands.pop_back();
    } else {
      ++i;
    }
  }
  bool released_parent;
  do {
    released_parent = false;
    for (size_t i = 0; i < retired.size();) {
      const u32 index = retired[i];
      auto &slot = slots[index];
      bool ready = true;
      if (!recordings.empty() && recordings.front() <= slot.retire_through)
        ready = false;
      else if (slot.pins.load(std::memory_order_seq_cst) != 0)
        ready = false;
      else {
        for (size_t q = 0; q < QueueCount; ++q) {
          if (slot.last_use[q] > complete[q]) {
            ready = false;
            break;
          }
        }
      }
      if (!ready) {
        ++i;
        continue;
      }
      if (slot.wsi_image && slot.native && slot.parent != InvalidIndex &&
          slots[slot.parent].native) {
        backend->RecycleBorrowed(*slots[slot.parent].native, std::move(slot.native));
      } else {
        slot.native.reset();
      }
      if (slot.kind == ResourceKind::Swapchain)
        std::erase(swapchains, index);
      if (slot.parent != InvalidIndex) {
        slots[slot.parent].pins.fetch_sub(1, std::memory_order_acq_rel);
        released_parent = true;
      }
      if (slot.generation.load(std::memory_order_relaxed) < GenerationMask) {
        slot.generation.fetch_add(1, std::memory_order_release);
        slot.next_free = free_head;
        free_head = index;
      }
      retired[i] = retired.back();
      retired.pop_back();
    }
  } while (released_parent);
  return {};
}

bool DeviceState::HasSwapchain(window::WindowHandle window) const {
  return std::ranges::any_of(swapchains, [&](u32 index) {
    return std::get<SwapchainDesc>(slots[index].info).window == window;
  });
}

Result<u32> DeviceState::Create(ResourceKind kind, const CreateInfo &desc, ResourceInfo info,
                                u64 heap, u64 offset) {
  std::array<NativeObject *, 4> dependencies{};
  std::array<u32, 4> pinned_slots{InvalidIndex, InvalidIndex, InvalidIndex, InvalidIndex};
  size_t dependency_count = 0;
  u32 parent = InvalidIndex;
  u64 placement_size = 0;
  /* Views are validated against their texture and recorded with resolved ranges. */
  std::optional<CreateInfo> resolved_view;
  auto unpin_deps = [&]() noexcept {
    for (size_t i = 0; i < dependency_count; ++i) {
      if (pinned_slots[i] != InvalidIndex)
        slots[pinned_slots[i]].pins.fetch_sub(1, std::memory_order_acq_rel);
    }
  };
  {
    std::unique_lock lock(mutex);
    if (lost.load(std::memory_order_acquire))
      return Lost();
    if (free_head == InvalidIndex && slots.size() > SlotMask) {
      if (const auto collected = Collect(); !collected)
        return std::unexpected(collected.error());
    }
    if (const auto *swapchain = std::get_if<SwapchainDesc>(&desc);
        swapchain && HasSwapchain(swapchain->window)) {
      if (const auto collected = Collect(); !collected)
        return std::unexpected(collected.error());
      if (HasSwapchain(swapchain->window))
        return Invalid("The window already has a swapchain");
    }
    if (heap) {
      auto *slot = Lookup(heap, ResourceKind::MemoryHeap);
      if (!slot)
        return Invalid("Invalid transient heap");
      const auto &heap_desc = std::get<TransientHeapDesc>(slot->info);
      Result<MemoryRequirements> req;
      if (const auto *buffer = std::get_if<BufferDesc>(&desc)) {
        if (buffer->memory != MemoryAccess::Device)
          return Invalid("Placed buffers require device memory");
        req = Observe(backend->Requirements(*buffer));
      } else {
        req = Observe(backend->Requirements(std::get<TextureDesc>(desc)));
      }
      if (!req)
        return std::unexpected(req.error());
      if (req->requires_dedicated || req->allocation_class != heap_desc.allocation_class ||
          req->heap_kind != heap_desc.heap_kind ||
          (req->memory_types != 0 && slot->native->memory_type != InvalidIndex &&
           (req->memory_types & (1u << slot->native->memory_type)) == 0) ||
          offset % req->alignment || heap_desc.alignment % req->alignment ||
          !Fits(heap_desc.size, offset, req->size))
        return Invalid("Placement is incompatible with the heap");
      parent = static_cast<u32>(heap) & SlotMask;
      slot->pins.fetch_add(1, std::memory_order_acq_rel);
      pinned_slots[dependency_count] = parent;
      dependencies[dependency_count++] = slot->native.get();
      placement_size = req->size;
    }
    if (const auto *view = std::get_if<TextureViewDesc>(&desc)) {
      auto *slot = Lookup(view->texture.Bits(), ResourceKind::Texture);
      if (!slot)
        return Invalid("Invalid texture view source");
      if (slot->parent != InvalidIndex && slots[slot->parent].kind == ResourceKind::Swapchain)
        return Invalid("Swapchain images cannot have views");
      auto resolved = ResolveView(*view, std::get<TextureDesc>(slot->info));
      if (!resolved)
        return std::unexpected(resolved.error());
      info = *resolved;
      resolved_view.emplace(*resolved);
      parent = static_cast<u32>(view->texture.Bits()) & SlotMask;
      slot->pins.fetch_add(1, std::memory_order_acq_rel);
      pinned_slots[dependency_count] = parent;
      dependencies[dependency_count++] = slot->native.get();
    }
    const auto shader = [&](ShaderHandle handle, ShaderStage expected) {
      auto *slot = Lookup(handle.Bits(), ResourceKind::Shader);
      if (!slot || std::get<ShaderStage>(slot->info) != expected)
        return false;
      const u32 slot_idx = static_cast<u32>(handle.Bits()) & SlotMask;
      slot->pins.fetch_add(1, std::memory_order_acq_rel);
      pinned_slots[dependency_count] = slot_idx;
      dependencies[dependency_count++] = slot->native.get();
      return true;
    };
    if (const auto *pipeline = std::get_if<GraphicsPipelineDesc>(&desc)) {
      if (!shader(pipeline->vertex, ShaderStage::Vertex) ||
          (pipeline->fragment && !shader(pipeline->fragment, ShaderStage::Fragment)) ||
          (pipeline->hull && !shader(pipeline->hull, ShaderStage::Hull)) ||
          (pipeline->domain && !shader(pipeline->domain, ShaderStage::Domain))) {
        unpin_deps();
        return Invalid("Invalid graphics pipeline shader");
      }
    }
    if (const auto *pipeline = std::get_if<ComputePipelineDesc>(&desc))
      if (!shader(pipeline->shader, ShaderStage::Compute)) {
        unpin_deps();
        return Invalid("Invalid compute shader");
      }
  }
  /* Release DeviceState::mutex across blocking driver/PSO/allocator calls. */
  auto native = Observe(backend->CreateObject(resolved_view ? *resolved_view : desc,
                                              {dependencies.data(), dependency_count}, offset));
  std::unique_lock lock(mutex);
  if (!native) {
    unpin_deps();
    return std::unexpected(native.error());
  }
  if (lost.load(std::memory_order_acquire)) {
    unpin_deps();
    return Lost();
  }
  if (kind == ResourceKind::TextureView && !slots[parent].live.load(std::memory_order_acquire)) {
    unpin_deps();
    return Invalid("Texture was destroyed while its view was created");
  }
  auto index = Allocate(kind, std::move(info), std::move(*native), parent,
                        parent != InvalidIndex ? offset : 0,
                        parent != InvalidIndex ? placement_size : 0, true);
  unpin_deps();
  if (index && kind == ResourceKind::TextureView)
    slots[parent].views.push_back(*index);
  if (index && kind == ResourceKind::Swapchain)
    swapchains.push_back(*index);
  return index;
}

Slot *DeviceState::LookupAcquisition(const Acquisition &acquired) {
  auto *slot = Lookup(acquired.swapchain.Bits(), ResourceKind::Swapchain);
  return slot && acquired.serial && slot->acquisition == acquired.serial &&
                 slot->image < slots.size() &&
                 Lookup(acquired.image.Bits(), ResourceKind::Texture) == &slots[slot->image]
             ? slot
             : nullptr;
}
void DeviceState::InvalidateAcquisition(Slot &swapchain) {
  (void)Retire(swapchain.image);
  swapchain.image = InvalidIndex;
  swapchain.acquisition = 0;
  swapchain.submitted = false;
}

Result<TimelinePoint> DeviceState::Submit(QueueType queue, EncoderState *encoder,
                                          const SubmitDesc &desc) {
  if (encoder) {
    EncoderState *single[1] = {encoder};
    return SubmitBatch(queue, single, desc);
  }
  return SubmitBatch(queue, {}, desc);
}

Result<TimelinePoint> DeviceState::SubmitBatch(QueueType queue,
                                               std::span<EncoderState *const> encoders,
                                               const SubmitDesc &desc) {
  std::unique_lock wsi_lock(wsi_mutex, std::defer_lock);
  if (desc.acquisition)
    wsi_lock.lock();
  std::scoped_lock submit_lock(submit_mutex);
  const auto canonical = backend->canonical[QueueIndex(queue)];
  const size_t queue_index = QueueIndex(canonical);
  std::array<NativeWait, 8> inline_waits{};
  std::vector<NativeWait> large_waits;
  size_t wait_count = 0;
  std::array<NativeEncoder *, 16> inline_native{};
  std::vector<NativeEncoder *> large_native;
  std::span<NativeEncoder *> native_encoders{inline_native};
  if (encoders.size() > inline_native.size()) {
    large_native.resize(encoders.size());
    native_encoders = large_native;
  }
  native_encoders = native_encoders.first(encoders.size());
  Slot *swapchain = nullptr;
  NativeObject *wsi_native = nullptr;
  TimelinePoint point{};
  {
    std::unique_lock lock(mutex);
    if (lost.load(std::memory_order_acquire))
      return Lost();
    for (const auto &wait : desc.waits) {
      const auto &wp = wait.point;
      if (wp.device != device || !ValidQueue(wp.queue) || !wp.value ||
          wp.value > issued[QueueIndex(wp.queue)] || wait.stage == PipelineStage::None)
        return Invalid("Invalid timeline wait");
      NativeWait *begin = large_waits.empty() ? inline_waits.data() : large_waits.data();
      NativeWait *end = begin + wait_count;
      NativeWait *matching = std::ranges::find(begin, end, wp.queue, &NativeWait::queue);
      if (matching == end) {
        const NativeWait entry{wp.queue, wp.value, wait.stage};
        if (large_waits.empty() && wait_count < inline_waits.size()) {
          inline_waits[wait_count++] = entry;
        } else {
          if (large_waits.empty())
            large_waits.assign(inline_waits.begin(), inline_waits.begin() + wait_count);
          large_waits.push_back(entry);
          ++wait_count;
        }
      } else {
        matching->value = std::max(matching->value, wp.value);
        matching->stage = matching->stage | wait.stage;
      }
    }
    if (desc.acquisition) {
      swapchain = LookupAcquisition(*desc.acquisition);
      if (!swapchain || swapchain->submitted || queue != QueueType::Graphics || encoders.empty())
        return Invalid("Acquisition cannot be submitted");
      wsi_native = swapchain->native.get();
    }
    bool references_swapchain = false;
    for (size_t i = 0; i < encoders.size(); ++i) {
      EncoderState *encoder = encoders[i];
      if (!encoder || !encoder->native || encoder->queue != queue)
        return Invalid("Invalid command encoder in submission batch");
      if (encoder->rendering)
        return Invalid("Rendering is still active");
      for (u32 index : encoder->references) {
        const Slot &slot = slots[index];
        if (slot.kind == ResourceKind::Texture && slot.parent != InvalidIndex &&
            slots[slot.parent].kind == ResourceKind::Swapchain &&
            (!swapchain || swapchain->image != index))
          return Invalid("Swapchain image does not belong to the submitted acquisition");
      }
      if (swapchain && encoder->IsPinned(swapchain->image))
        references_swapchain = true;
      native_encoders[i] = encoder->native.get();
    }
    if (swapchain && !references_swapchain)
      return Invalid("Submission must reference the acquired image");
    if (!encoders.empty())
      commands.reserve(commands.size() + encoders.size());
    if (issued[queue_index] == WholeSize)
      return Failure("RHI timeline exhausted");
    point = TimelinePoint{issued[queue_index] + 1, device, canonical};
    submitting[queue_index] = point.value;
  }
  const std::span<const NativeWait> waits{
      large_waits.empty() ? inline_waits.data() : large_waits.data(), wait_count};
  auto result =
      Observe(backend->SubmitBatch(queue, native_encoders, point.value, waits, wsi_native));
  if (!result)
    return std::unexpected(result.error());
  std::unique_lock lock(mutex);
  issued[queue_index] = point.value;
  if (swapchain)
    swapchain->submitted = true;
  for (EncoderState *encoder : encoders) {
    if (encoder->recording) {
      for (u32 index : retired)
        if (slots[index].retire_through >= encoder->recording)
          slots[index].last_use[queue_index] = point.value;
      std::erase(recordings, encoder->recording);
      encoder->recording = 0;
    }
    for (u32 index : encoder->references) {
      slots[index].last_use[queue_index] = point.value;
      slots[index].pins.fetch_sub(1, std::memory_order_acq_rel);
    }
    encoder->references.clear();
    encoder->pinned_bits.clear();
    commands.push_back({std::move(encoder->native), point});
  }
  return point;
}

EncoderState::~EncoderState() {
  native.reset();
  if (recording) {
    std::unique_lock lock(device.mutex);
    std::erase(device.recordings, recording);
  }
  for (u32 index : references)
    device.slots[index].pins.fetch_sub(1, std::memory_order_acq_rel);
}
Result<EncoderState::Resolved> EncoderState::Resolve(Reference ref) {
  if (auto *slot = device.Lookup(ref.bits, ref.kind))
    return Resolved{slot, static_cast<u32>(ref.bits) & SlotMask};
  return Invalid("Invalid RHI resource handle");
}
void EncoderState::Pin(u32 index) {
  const size_t word = index >> 6;
  const u64 mask = u64{1} << (index & 63u);
  if (word < pinned_bits.size() && (pinned_bits[word] & mask) != 0)
    return;
  if (word >= pinned_bits.size())
    pinned_bits.resize(word + 1, 0);
  pinned_bits[word] |= mask;
  references.push_back(index);
  device.slots[index].pins.fetch_add(1, std::memory_order_acq_rel);
}
Result<EncoderState::Resolved> EncoderState::AcquirePin(Reference ref) {
  const u32 index = static_cast<u32>(ref.bits) & SlotMask;
  if (ref.bits == 0 || index >= device.slots.size() || u16(ref.bits >> 44) != device.device ||
      ResourceKind(ref.bits >> 60) != ref.kind)
    return Invalid("Invalid RHI resource handle");
  Slot &slot = device.slots[index];
  const u32 expected_gen = static_cast<u32>((ref.bits >> 20) & GenerationMask);
  if (IsPinned(index)) {
    if (!slot.live.load(std::memory_order_acquire) || slot.kind != ref.kind ||
        slot.generation.load(std::memory_order_acquire) != expected_gen)
      return Invalid("Invalid RHI resource handle");
    return Resolved{&slot, index};
  }
  /* Lock-free pin-before-validate: seq_cst pair with Retire() and Collect()
   * guarantees native storage cannot be reclaimed once live is observed true. */
  slot.pins.fetch_add(1, std::memory_order_seq_cst);
  if (!slot.live.load(std::memory_order_seq_cst) || slot.kind != ref.kind ||
      slot.generation.load(std::memory_order_acquire) != expected_gen) {
    slot.pins.fetch_sub(1, std::memory_order_acq_rel);
    return Invalid("Invalid RHI resource handle");
  }
  const size_t word = index >> 6;
  const u64 mask = u64{1} << (index & 63u);
  if (word >= pinned_bits.size())
    pinned_bits.resize(word + 1, 0);
  pinned_bits[word] |= mask;
  references.push_back(index);
  return Resolved{&slot, index};
}
void EncoderState::RollbackPins(size_t target_size) noexcept {
  while (references.size() > target_size) {
    const u32 index = references.back();
    references.pop_back();
    const size_t word = index >> 6;
    const u64 mask = u64{1} << (index & 63u);
    if (word < pinned_bits.size())
      pinned_bits[word] &= ~mask;
    device.slots[index].pins.fetch_sub(1, std::memory_order_acq_rel);
  }
}
VoidResult EncoderState::Record(const Operation &op, std::span<const Reference> resources) {
  if (device.lost.load(std::memory_order_acquire))
    return device.Lost();
  if (resources.empty())
    return device.Observe(device.backend->Record(*native, op, {}));
  std::array<NativeObject *, 18> inline_objects;
  std::array<Slot *, 18> inline_slots;
  std::vector<NativeObject *> large_objects;
  std::vector<Slot *> large_slots;
  std::span<NativeObject *> objects{inline_objects};
  std::span<Slot *> slots{inline_slots};
  if (resources.size() > inline_objects.size()) {
    large_objects.resize(resources.size());
    large_slots.resize(resources.size());
    objects = large_objects;
    slots = large_slots;
  }
  objects = objects.first(resources.size());
  slots = slots.first(resources.size());
  const size_t prev_refs = references.size();
  for (size_t i = 0; i < resources.size(); ++i) {
    auto resolved = AcquirePin(resources[i]);
    if (!resolved) {
      RollbackPins(prev_refs);
      return std::unexpected(resolved.error());
    }
    slots[i] = resolved->slot;
    objects[i] = resolved->slot->native.get();
  }
  if (device.validation_enabled) {
    if (auto result = ValidateOperation(op, slots); !result) {
      RollbackPins(prev_refs);
      return result;
    }
  }
  return device.Observe(device.backend->Record(*native, op, objects));
}
VoidResult EncoderState::Use(Reference ref) {
  if (device.lost.load(std::memory_order_acquire))
    return device.Lost();
  auto resolved = AcquirePin(ref);
  if (!resolved)
    return std::unexpected(resolved.error());
  return {};
}
} /* namespace mosaic::rhi::detail */

namespace mosaic::rhi {
using namespace detail;

namespace {
template <typename Handle>
Result<Handle> Make(DeviceState &state, ResourceKind kind, const CreateInfo &create,
                    ResourceInfo info = {}, Placement placement = {}) {
  std::unique_lock wsi_lock(state.wsi_mutex, std::defer_lock);
  if (kind == ResourceKind::Swapchain)
    wsi_lock.lock();
  const auto index =
      state.Create(kind, create, std::move(info), placement.heap.Bits(), placement.offset);
  if (!index)
    return std::unexpected(index.error());
  const u32 gen = state.slots[*index].generation.load(std::memory_order_acquire);
  return Handle::FromBits(Encode(*index, gen, state.device, kind));
}
VoidResult DestroyHandle(DeviceState &state, u64 bits, ResourceKind kind) {
  std::unique_lock wsi_lock(state.wsi_mutex, std::defer_lock);
  if (kind == ResourceKind::Swapchain)
    wsi_lock.lock();
  NativeObject *swapchain_native = nullptr;
  {
    std::unique_lock lock(state.mutex);
    auto *slot = state.Lookup(bits, kind);
    if (!slot)
      return Invalid("Invalid RHI resource handle");
    if (kind == ResourceKind::Texture && slot->parent != InvalidIndex &&
        state.slots[slot->parent].kind == ResourceKind::Swapchain)
      return Invalid("Acquired texture is borrowed");
    if (kind != ResourceKind::Swapchain || state.lost.load(std::memory_order_acquire))
      return state.Retire(static_cast<u32>(bits) & SlotMask);
    if (slot->acquisition)
      return Invalid("Release or present the acquired image first");
    swapchain_native = slot->native.get();
  }
  auto ready = state.Observe(state.backend->RetireSwapchain(*swapchain_native));
  if (!ready)
    return ready;
  std::unique_lock lock(state.mutex);
  return state.Retire(static_cast<u32>(bits) & SlotMask);
}
Result<u32> Descriptor(DeviceState &state, u64 bits, ResourceKind kind, DescriptorTable table) {
  std::shared_lock lock(state.mutex);
  const auto *slot = state.Lookup(bits, kind);
  if (!slot || table >= DescriptorTable::Count)
    return Invalid("Invalid descriptor query");
  const u32 index = slot->native->descriptor[static_cast<size_t>(table)];
  if (index == InvalidIndex)
    return Invalid("Resource has no index in the requested descriptor table");
  return index;
}
VoidResult SyncMapped(DeviceState &state, BufferHandle handle, u64 offset, u64 size, bool flush) {
  std::unique_lock lock(state.mutex);
  if (state.lost.load(std::memory_order_acquire))
    return state.Lost();
  const auto *slot = state.Lookup(handle.Bits(), ResourceKind::Buffer);
  if (!slot || slot->native->mapped.empty() || !Fits(slot->native->mapped.size(), offset, size))
    return Invalid("Invalid mapped buffer range");
  if (size == WholeSize)
    size = slot->native->mapped.size() - offset;
  if (!size)
    return {};
  return state.Observe(state.backend->SyncMapped(*slot->native, offset, size, flush));
}
} /* namespace */

RhiDevice::RhiDevice(std::unique_ptr<DeviceState> state) : state_(std::move(state)) {}
RhiDevice::~RhiDevice() = default;

Result<std::unique_ptr<RhiDevice>> RhiDevice::Create(const DeviceDesc &desc) {
  u32 tag = next_device.load(std::memory_order_relaxed);
  do {
    if (tag > std::numeric_limits<u16>::max())
      return Failure("RHI device tag space exhausted");
  } while (!next_device.compare_exchange_weak(tag, tag + 1, std::memory_order_relaxed));
  auto backend = CreateBackend(desc);
  if (!backend)
    return std::unexpected(backend.error());
  auto state = std::make_unique<DeviceState>(std::move(*backend), u16(tag), desc.validation);
  state->presentation_window = desc.presentation_window;
  return std::unique_ptr<RhiDevice>(new RhiDevice(std::move(state)));
}
DeviceCaps RhiDevice::GetCaps() const noexcept { return state_->backend->caps; }
MemoryBudget RhiDevice::QueryMemoryBudget() const {
  if (state_->lost.load(std::memory_order_acquire))
    return {};
  return state_->backend->QueryMemoryBudget();
}
bool RhiDevice::SameQueue(QueueType a, QueueType b) const noexcept {
  return ValidQueue(a) && ValidQueue(b) &&
         state_->backend->canonical[QueueIndex(a)] == state_->backend->canonical[QueueIndex(b)];
}
Result<BufferHandle> RhiDevice::CreateBuffer(const BufferDesc &desc) {
  if (!Valid(desc))
    return Invalid("Invalid buffer descriptor");
  return Make<BufferHandle>(*state_, ResourceKind::Buffer, desc, desc);
}
Result<TextureHandle> RhiDevice::CreateTexture(const TextureDesc &desc) {
  if (!Valid(desc))
    return Invalid("Invalid texture descriptor");
  return Make<TextureHandle>(*state_, ResourceKind::Texture, desc, desc);
}
Result<SamplerHandle> RhiDevice::CreateSampler(const SamplerDesc &desc) {
  return Make<SamplerHandle>(*state_, ResourceKind::Sampler, desc);
}
Result<ShaderHandle> RhiDevice::CreateShader(const ShaderDesc &desc) {
  if (desc.stage > ShaderStage::Domain || desc.format > ShaderBinaryFormat::NativeBinary ||
      desc.bytecode.empty())
    return Invalid("Invalid shader descriptor or empty bytecode");
  return Make<ShaderHandle>(*state_, ResourceKind::Shader, desc, desc.stage);
}
Result<PipelineHandle> RhiDevice::CreateGraphicsPipeline(const GraphicsPipelineDesc &desc) {
  if (desc.vertex_entry.empty() || (desc.fragment && desc.fragment_entry.empty()) ||
      (desc.hull && desc.hull_entry.empty()) || (desc.domain && desc.domain_entry.empty()) ||
      desc.color_formats.size() > 8 || !std::has_single_bit(desc.samples) || desc.samples > 64)
    return Invalid("Invalid graphics pipeline descriptor");
  return Make<PipelineHandle>(*state_, ResourceKind::Pipeline, desc, false);
}
Result<PipelineHandle> RhiDevice::CreateComputePipeline(const ComputePipelineDesc &desc) {
  if (desc.entry.empty())
    return Invalid("Invalid compute entry point");
  return Make<PipelineHandle>(*state_, ResourceKind::Pipeline, desc, true);
}
Result<MemoryRequirements> RhiDevice::GetBufferMemoryRequirements(const BufferDesc &desc) {
  std::shared_lock lock(state_->mutex);
  if (state_->lost.load(std::memory_order_acquire))
    return state_->Lost();
  if (!Valid(desc))
    return Invalid("Invalid buffer descriptor");
  return state_->Observe(state_->backend->Requirements(desc));
}
Result<MemoryRequirements> RhiDevice::GetTextureMemoryRequirements(const TextureDesc &desc) {
  std::shared_lock lock(state_->mutex);
  if (state_->lost.load(std::memory_order_acquire))
    return state_->Lost();
  if (!Valid(desc))
    return Invalid("Invalid texture descriptor");
  return state_->Observe(state_->backend->Requirements(desc));
}
Result<TextureViewHandle> RhiDevice::CreateTextureView(const TextureViewDesc &desc) {
  return Make<TextureViewHandle>(*state_, ResourceKind::TextureView, desc);
}
Result<MemoryHeapHandle> RhiDevice::CreateTransientHeap(const TransientHeapDesc &desc) {
  if (!desc.size || !std::has_single_bit(desc.alignment) ||
      desc.allocation_class > MemoryClass::OptimalImage ||
      (desc.heap_kind != HeapKind::GpuOnly && desc.heap_kind != HeapKind::RenderTargetTransient))
    return Invalid("Invalid transient heap descriptor");
  return Make<MemoryHeapHandle>(*state_, ResourceKind::MemoryHeap, desc, desc);
}
Result<BufferHandle> RhiDevice::CreatePlacedBuffer(const BufferDesc &desc, Placement placement) {
  if (!Valid(desc) || !placement.heap)
    return Invalid("Invalid placed buffer descriptor");
  return Make<BufferHandle>(*state_, ResourceKind::Buffer, desc, desc, placement);
}
Result<TextureHandle> RhiDevice::CreatePlacedTexture(const TextureDesc &desc, Placement placement) {
  if (!Valid(desc) || !placement.heap)
    return Invalid("Invalid placed texture descriptor");
  return Make<TextureHandle>(*state_, ResourceKind::Texture, desc, desc, placement);
}
VoidResult RhiDevice::Destroy(BufferHandle h) {
  return DestroyHandle(*state_, h.Bits(), ResourceKind::Buffer);
}
VoidResult RhiDevice::Destroy(TextureHandle h) {
  return DestroyHandle(*state_, h.Bits(), ResourceKind::Texture);
}
VoidResult RhiDevice::Destroy(SamplerHandle h) {
  return DestroyHandle(*state_, h.Bits(), ResourceKind::Sampler);
}
VoidResult RhiDevice::Destroy(ShaderHandle h) {
  return DestroyHandle(*state_, h.Bits(), ResourceKind::Shader);
}
VoidResult RhiDevice::Destroy(PipelineHandle h) {
  return DestroyHandle(*state_, h.Bits(), ResourceKind::Pipeline);
}
VoidResult RhiDevice::Destroy(MemoryHeapHandle h) {
  return DestroyHandle(*state_, h.Bits(), ResourceKind::MemoryHeap);
}
VoidResult RhiDevice::Destroy(SwapchainHandle h) {
  return DestroyHandle(*state_, h.Bits(), ResourceKind::Swapchain);
}
VoidResult RhiDevice::Destroy(TextureViewHandle h) {
  return DestroyHandle(*state_, h.Bits(), ResourceKind::TextureView);
}
Result<u32> RhiDevice::GetBindlessIndex(TextureViewHandle h, DescriptorTable table) const {
  return Descriptor(*state_, h.Bits(), ResourceKind::TextureView, table);
}
Result<u32> RhiDevice::GetBindlessIndex(BufferHandle h, DescriptorTable table) const {
  return Descriptor(*state_, h.Bits(), ResourceKind::Buffer, table);
}
Result<ImageAspect> RhiDevice::GetTextureAspects(TextureHandle h) const {
  std::shared_lock lock(state_->mutex);
  const auto *slot = state_->Lookup(h.Bits(), ResourceKind::Texture);
  if (!slot)
    return Invalid("Invalid texture handle");
  return detail::Aspects(std::get<TextureDesc>(slot->info).format);
}
Result<u32> RhiDevice::GetBindlessIndex(TextureHandle h, DescriptorTable table) const {
  return Descriptor(*state_, h.Bits(), ResourceKind::Texture, table);
}
Result<u32> RhiDevice::GetBindlessIndex(SamplerHandle h, DescriptorTable table) const {
  return Descriptor(*state_, h.Bits(), ResourceKind::Sampler, table);
}
Result<u64> RhiDevice::GetBufferDeviceAddress(BufferHandle handle) const {
  std::shared_lock lock(state_->mutex);
  const auto *slot = state_->Lookup(handle.Bits(), ResourceKind::Buffer);
  if (!slot || !slot->native->address)
    return Invalid("Buffer has no device address");
  return slot->native->address;
}
VoidResult RhiDevice::WaitForBufferReuse(BufferHandle handle) {
  std::array<u64, QueueCount> last{};
  {
    std::shared_lock lock(state_->mutex);
    const auto *slot = state_->Lookup(handle.Bits(), ResourceKind::Buffer);
    if (!slot || slot->pins.load(std::memory_order_acquire))
      return Invalid("Buffer missing or referenced by an open encoder");
    last = slot->last_use;
  }
  for (size_t i = 0; i < last.size(); ++i)
    if (last[i]) {
      auto ready = Wait(TimelinePoint{last[i], state_->device, QueueType(i)}, WholeSize);
      if (!ready)
        return std::unexpected(ready.error());
      if (!*ready)
        return Failure("Buffer reuse wait timed out");
    }
  return {};
}
Result<std::array<u64, 3>> RhiDevice::GetBufferLastUse(BufferHandle handle) const {
  std::shared_lock lock(state_->mutex);
  if (state_->lost.load(std::memory_order_acquire))
    return state_->Lost();
  const auto *slot = state_->Lookup(handle.Bits(), ResourceKind::Buffer);
  if (!slot)
    return Invalid("Invalid buffer handle");
  if (slot->pins.load(std::memory_order_acquire) != 0) {
    std::array<u64, 3> pending{};
    for (size_t q = 0; q < QueueCount; ++q) {
      if (state_->backend->canonical[q] == QueueType(q))
        pending[q] = WholeSize;
    }
    return pending;
  }
  return slot->last_use;
}
Result<std::span<std::byte>> RhiDevice::MapBuffer(BufferHandle handle) {
  std::shared_lock lock(state_->mutex);
  const auto *slot = state_->Lookup(handle.Bits(), ResourceKind::Buffer);
  if (!slot || slot->native->mapped.empty())
    return Invalid("Buffer is not host visible");
  return slot->native->mapped;
}
VoidResult RhiDevice::FlushMappedBuffer(BufferHandle h, u64 offset, u64 size) {
  return SyncMapped(*state_, h, offset, size, true);
}
VoidResult RhiDevice::InvalidateMappedBuffer(BufferHandle h, u64 offset, u64 size) {
  return SyncMapped(*state_, h, offset, size, false);
}
Result<CommandEncoder> RhiDevice::BeginCommands(QueueType queue) {
  if (!ValidQueue(queue))
    return Invalid("Invalid command queue");
  if (state_->lost.load(std::memory_order_acquire))
    return state_->Lost();
  auto impl = state_->Observe(state_->backend->Begin(queue));
  if (!impl)
    return std::unexpected(impl.error());
  auto encoder = std::make_unique<EncoderState>(*state_, queue, std::move(*impl));
  {
    std::unique_lock lock(state_->mutex);
    if (state_->lost.load(std::memory_order_acquire))
      return state_->Lost();
    encoder->recording = state_->next_recording++;
    state_->recordings.push_back(encoder->recording);
  }
  return CommandEncoder(std::move(encoder));
}
Result<TimelinePoint> RhiDevice::Submit(CommandEncoder &&encoder, const SubmitDesc &desc) {
  auto command = std::move(encoder.state_);
  if (!command || &command->device != state_.get())
    return Invalid("Invalid command encoder");
  return state_->Submit(command->queue, command.get(), desc);
}
Result<TimelinePoint> RhiDevice::Submit(std::span<CommandEncoder> encoders,
                                        const SubmitDesc &desc) {
  if (encoders.empty())
    return Invalid("Cannot submit an empty encoder batch");
  std::vector<std::unique_ptr<EncoderState>> owned;
  owned.reserve(encoders.size());
  std::vector<EncoderState *> raw;
  raw.reserve(encoders.size());
  for (auto &encoder : encoders) {
    owned.push_back(std::move(encoder.state_));
    if (!owned.back() || &owned.back()->device != state_.get())
      return Invalid("Invalid command encoder in batch");
    raw.push_back(owned.back().get());
  }
  const QueueType queue = raw[0]->queue;
  for (size_t i = 1; i < raw.size(); ++i) {
    if (raw[i]->queue != queue)
      return Invalid("All encoders in a batch must target the same queue");
  }
  return state_->SubmitBatch(queue, raw, desc);
}
Result<TimelinePoint> RhiDevice::Signal(QueueType queue) {
  if (!ValidQueue(queue))
    return Invalid("Invalid command queue");
  return state_->Submit(queue, nullptr, {});
}
Result<u64> RhiDevice::QueryTimeline(QueueType queue) {
  if (!ValidQueue(queue))
    return Invalid("Invalid command queue");
  std::shared_lock lock(state_->mutex);
  if (state_->lost.load(std::memory_order_acquire))
    return state_->Lost();
  return state_->Observe(state_->backend->Query(state_->backend->canonical[QueueIndex(queue)]));
}
Result<bool> RhiDevice::Wait(TimelinePoint point, u64 timeout) {
  {
    std::shared_lock lock(state_->mutex);
    if (state_->lost.load(std::memory_order_acquire))
      return state_->Lost();
    if (point.device != state_->device || !ValidQueue(point.queue) || !point.value ||
        point.value > state_->issued[QueueIndex(point.queue)])
      return Invalid("Invalid timeline point");
  }
  return state_->Observe(state_->backend->Wait(point.queue, point.value, timeout));
}
VoidResult RhiDevice::CollectGarbage() {
  std::unique_lock lock(state_->mutex);
  return state_->Collect();
}
VoidResult RhiDevice::FlushPipelineCache() {
  if (state_->lost.load(std::memory_order_acquire))
    return state_->Lost();
  return state_->Observe(state_->backend->FlushPipelineCache());
}
std::vector<GpuPassTiming> RhiDevice::GetLastGpuTimings() const {
  return state_->backend->GetLastGpuTimings();
}
Result<SwapchainHandle> RhiDevice::CreateSwapchain(const SwapchainDesc &desc) {
  if (!desc.width || !desc.height || !GetCaps().presentation)
    return Invalid("Presentation is unavailable or swapchain extent is empty");
  if (desc.composite_alpha > CompositeAlpha::Inherit)
    return Invalid("Invalid swapchain composite alpha");
  SwapchainDesc resolved = desc;
  if (!resolved.window.IsValid())
    resolved.window = state_->presentation_window;
  return Make<SwapchainHandle>(*state_, ResourceKind::Swapchain, resolved, resolved);
}
Result<Format> RhiDevice::GetSwapchainFormat(SwapchainHandle handle) const {
  std::shared_lock lock(state_->mutex);
  if (state_->lost.load(std::memory_order_acquire))
    return state_->Lost();
  const auto *slot = state_->Lookup(handle.Bits(), ResourceKind::Swapchain);
  if (!slot || !slot->native)
    return Invalid("Invalid swapchain handle");
  return state_->backend->GetSwapchainFormat(*slot->native);
}
Result<CompositeAlpha> RhiDevice::GetSwapchainCompositeAlpha(SwapchainHandle handle) const {
  std::shared_lock lock(state_->mutex);
  if (state_->lost.load(std::memory_order_acquire))
    return state_->Lost();
  const auto *slot = state_->Lookup(handle.Bits(), ResourceKind::Swapchain);
  if (!slot || !slot->native)
    return Invalid("Invalid swapchain handle");
  return state_->backend->GetSwapchainCompositeAlpha(*slot->native);
}
VoidResult RhiDevice::ResizeSwapchain(SwapchainHandle handle, const SwapchainDesc &desc) {
  std::scoped_lock wsi_lock(state_->wsi_mutex);
  NativeObject *old = nullptr;
  Slot *slot = nullptr;
  SwapchainDesc resolved = desc;
  {
    std::unique_lock lock(state_->mutex);
    if (state_->lost.load(std::memory_order_acquire))
      return state_->Lost();
    slot = state_->Lookup(handle.Bits(), ResourceKind::Swapchain);
    if (!slot || slot->acquisition || !desc.width || !desc.height ||
        desc.composite_alpha > CompositeAlpha::Inherit)
      return Invalid("Swapchain cannot be resized");
    resolved.window = std::get<SwapchainDesc>(slot->info).window;
    if (desc.window.IsValid() && desc.window != resolved.window)
      return Invalid("A swapchain cannot move to another window");
    old = slot->native.get();
  }
  const auto ready = state_->Observe(state_->backend->RetireSwapchain(*old));
  if (!ready)
    return ready;
  {
    std::unique_lock lock(state_->mutex);
    if (const auto collected = state_->Collect(); !collected)
      return collected;
    if (slot->pins.load(std::memory_order_acquire) != 0)
      return Invalid("A command encoder retains a swapchain image");
  }
  auto next = state_->Observe(state_->backend->CreateObject(resolved, {&old, 1}, 0));
  if (!next)
    return std::unexpected(next.error());
  std::unique_lock lock(state_->mutex);
  slot->native = std::move(*next);
  slot->info = resolved;
  return {};
}
Result<Acquisition> RhiDevice::Acquire(SwapchainHandle handle, u64 timeout) {
  std::scoped_lock wsi_lock(state_->wsi_mutex);
  const u32 swapchain_index = static_cast<u32>(handle.Bits()) & SlotMask;
  u32 tex_index = InvalidIndex;
  NativeObject *sc_native = nullptr;
  {
    std::unique_lock lock(state_->mutex);
    if (state_->lost.load(std::memory_order_acquire))
      return state_->Lost();
    if (const auto collected = state_->Collect(); !collected)
      return std::unexpected(collected.error());
    auto *slot = state_->Lookup(handle.Bits(), ResourceKind::Swapchain);
    if (!slot || slot->acquisition)
      return Invalid("Swapchain already has an acquisition or is invalid");
    if (state_->next_acquisition == WholeSize)
      return Failure("Swapchain acquisition serial exhausted");
    state_->retired.reserve(state_->retired.size() + 1);
    const auto index =
        state_->Allocate(ResourceKind::Texture, {}, {}, swapchain_index, 0, 0, false);
    if (!index)
      return std::unexpected(index.error());
    tex_index = *index;
    sc_native = state_->slots[swapchain_index].native.get();
  }
  auto acquired = state_->Observe(state_->backend->Acquire(*sc_native, timeout));
  std::unique_lock lock(state_->mutex);
  if (!acquired || !acquired->image) {
    (void)state_->Retire(tex_index);
    if (!acquired)
      return std::unexpected(acquired.error());
    return Acquisition{.swapchain = handle, .image = {}, .status = acquired->status};
  }
  auto &slot = state_->slots[swapchain_index];
  Acquisition result{.swapchain = handle, .image = {}, .status = acquired->status};
  state_->slots[tex_index].native = std::move(acquired->image);
  state_->slots[tex_index].info = acquired->desc;
  slot.acquisition = state_->next_acquisition++;
  slot.image = tex_index;
  state_->slots[tex_index].wsi_image = true;
  state_->slots[tex_index].live.store(true, std::memory_order_seq_cst);
  result.image = TextureHandle::FromBits(
      Encode(tex_index, state_->slots[tex_index].generation.load(std::memory_order_acquire),
             state_->device, ResourceKind::Texture));
  result.serial = slot.acquisition;
  result.width = acquired->desc.width;
  result.height = acquired->desc.height;
  result.format = acquired->desc.format;
  return result;
}
Result<SwapchainStatus> RhiDevice::Present(const Acquisition &acquired) {
  std::scoped_lock wsi_lock(state_->wsi_mutex);
  Slot *slot = nullptr;
  NativeObject *sc_native = nullptr;
  {
    std::unique_lock lock(state_->mutex);
    if (state_->lost.load(std::memory_order_acquire))
      return state_->Lost();
    slot = state_->LookupAcquisition(acquired);
    if (!slot || !slot->submitted)
      return Invalid("Acquisition has no successful submission");
    state_->retired.reserve(state_->retired.size() + 1);
    sc_native = slot->native.get();
  }
  bool released = false;
  auto result = state_->Observe(state_->backend->Present(*sc_native, released));
  if (released || state_->lost.load(std::memory_order_acquire)) {
    std::unique_lock lock(state_->mutex);
    state_->InvalidateAcquisition(*slot);
  }
  return result;
}
VoidResult RhiDevice::ReleaseAcquiredImage(const Acquisition &acquired) {
  std::scoped_lock wsi_lock(state_->wsi_mutex);
  Slot *slot = nullptr;
  NativeObject *sc_native = nullptr;
  {
    std::unique_lock lock(state_->mutex);
    if (state_->lost.load(std::memory_order_acquire))
      return state_->Lost();
    slot = state_->LookupAcquisition(acquired);
    if (!slot)
      return Invalid("Invalid acquisition");
    state_->retired.reserve(state_->retired.size() + 1);
    sc_native = slot->native.get();
  }
  auto result = state_->Observe(state_->backend->Release(*sc_native));
  if (result) {
    std::unique_lock lock(state_->mutex);
    state_->InvalidateAcquisition(*slot);
  }
  return result;
}
VoidResult CommandEncoder::SetStencilReference(u32 ref) {
  if (!state_ || state_->queue != QueueType::Graphics)
    return Invalid("Stencil reference requires a graphics queue");
  if (state_->device.lost.load(std::memory_order_acquire))
    return state_->device.Lost();
  return state_->device.Observe(RecordSetStencilReference(*state_->native, ref));
}
VoidResult CommandEncoder::SetBlendConstants(const f32 rgba[4]) {
  if (!state_ || state_->queue != QueueType::Graphics || !rgba || !std::isfinite(rgba[0]) ||
      !std::isfinite(rgba[1]) || !std::isfinite(rgba[2]) || !std::isfinite(rgba[3]))
    return Invalid("Invalid blend constants");
  if (state_->device.lost.load(std::memory_order_acquire))
    return state_->device.Lost();
  return state_->device.Observe(RecordSetBlendConstants(*state_->native, rgba));
}

Result<BoundBuffer> RhiDevice::CreateBoundBuffer(const BufferDesc &desc, DescriptorTable table) {
  auto buf = CreateBuffer(desc);
  if (!buf) {
    return std::unexpected(std::move(buf.error()));
  }
  auto slot = GetBindlessIndex(*buf, table);
  if (!slot) {
    (void)Destroy(*buf);
    return std::unexpected(std::move(slot.error()));
  }
  return BoundBuffer{.handle = *buf, .slot = *slot};
}

Result<BoundTexture> RhiDevice::CreateBoundTexture(const TextureDesc &desc, bool sampled,
                                                   bool storage) {
  auto tex = CreateTexture(desc);
  if (!tex) {
    return std::unexpected(std::move(tex.error()));
  }
  BoundTexture out{.handle = *tex};
  if (sampled) {
    auto slot = GetBindlessIndex(*tex, DescriptorTable::SampledImage);
    if (!slot) {
      (void)Destroy(*tex);
      return std::unexpected(std::move(slot.error()));
    }
    out.sampled_slot = *slot;
  }
  if (storage) {
    auto slot = GetBindlessIndex(*tex, DescriptorTable::StorageImage);
    if (!slot) {
      (void)Destroy(*tex);
      return std::unexpected(std::move(slot.error()));
    }
    out.storage_slot = *slot;
  }
  return out;
}

Result<BoundSampler> RhiDevice::CreateBoundSampler(const SamplerDesc &desc) {
  auto samp = CreateSampler(desc);
  if (!samp) {
    return std::unexpected(std::move(samp.error()));
  }
  auto slot = GetBindlessIndex(*samp, DescriptorTable::Sampler);
  if (!slot) {
    (void)Destroy(*samp);
    return std::unexpected(std::move(slot.error()));
  }
  return BoundSampler{.handle = *samp, .slot = *slot};
}
} /* namespace mosaic::rhi */
