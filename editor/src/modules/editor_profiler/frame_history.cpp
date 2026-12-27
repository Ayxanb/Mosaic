#include "modules/editor_profiler/frame_history.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mosaic::editor {

namespace {

constexpr u64 kChooseInterval = 16u;
// How much more than a named pass another one must take to replace it, so that two passes of about
// the same time do not take turns.
constexpr f64 kStay = 1.25;

} // namespace

FrameHistory::FrameHistory()
    : frames_(std::make_unique<Frame[]>(kCapacity)), scratch_(std::make_unique<f32[]>(kCapacity)) {
  named_.fill(kNone);
}

bool FrameHistory::HasPass(u32 slot) const noexcept {
  return slot < kPasses && passes_[slot].last_seen > Dropped();
}

std::string_view FrameHistory::PassName(u32 slot) const noexcept {
  return HasPass(slot) ? std::string_view(passes_[slot].label.name) : std::string_view();
}

f32 FrameHistory::PassAverage(u32 slot) const noexcept {
  return HasPass(slot) ? static_cast<f32>(passes_[slot].total / size_) : 0.0f;
}

u32 FrameHistory::SlotOf(const char *name, u32 expected) noexcept {
  constexpr size_t kLength = sizeof(rhi::GpuPassTiming::name);
  // Passes mostly come in the order of the frame before.
  if (HasPass(expected) && std::strncmp(passes_[expected].label.name, name, kLength) == 0) {
    return expected;
  }
  u32 free = kNone;
  for (u32 slot = 0u; slot < kPasses; ++slot) {
    if (!HasPass(slot)) {
      free = std::min(free, slot);
    } else if (std::strncmp(passes_[slot].label.name, name, kLength) == 0) {
      return slot;
    }
  }
  if (free != kNone) {
    Pass &pass = passes_[free];
    // The same pass coming back wants its color again.
    if (std::strncmp(pass.label.name, name, kLength) != 0) {
      pass.place = kNone;
    }
    std::memcpy(pass.label.name, name, kLength);
    pass.label.name[kLength - 1u] = '\0';
    pass.total = 0.0;
  }
  return free;
}

void FrameHistory::DropOldest() noexcept {
  const Frame &oldest = At(0u);
  for (u32 slot = 0u; slot < kPasses; ++slot) {
    passes_[slot].total = std::max(passes_[slot].total - oldest.passes[slot], 0.0);
  }
  first_ = (first_ + 1u) % kCapacity;
  --size_;
}

void FrameHistory::Record(f32 frame_ms, f32 cpu_ms,
                          std::span<const rhi::GpuPassTiming> passes) noexcept {
  time_ += static_cast<f64>(frame_ms) / 1000.0;
  while (size_ == kCapacity || (size_ > 0u && At(0u).time < time_ - kSeconds)) {
    DropOldest();
  }
  Frame &frame = frames_[(first_ + size_) % kCapacity];
  frame = {.time = time_, .frame_ms = frame_ms, .cpu_ms = cpu_ms};
  u32 slot = kNone;
  for (const rhi::GpuPassTiming &timing : passes) {
    const f32 ms = static_cast<f32>(timing.gpu_ms);
    frame.gpu_ms += ms;
    slot = SlotOf(timing.name, slot == kNone ? 0u : slot + 1u);
    if (slot != kNone) {
      frame.passes[slot] += ms;
      passes_[slot].total += ms;
      passes_[slot].last_seen = recorded_ + 1u;
    }
  }
  ++size_;
  ++recorded_;
  if (recorded_ % kChooseInterval == 1u) {
    ChooseNamed();
  }
}

void FrameHistory::ChooseNamed() noexcept {
  std::array<u32, kPasses> order{};
  std::array<f64, kPasses> weight{};
  u32 count = 0u;
  for (u32 slot = 0u; slot < kPasses; ++slot) {
    if (HasPass(slot)) {
      const bool named = std::ranges::find(named_, slot) != named_.end();
      weight[slot] = passes_[slot].total * (named ? kStay : 1.0);
      order[count++] = slot;
    }
  }
  const u32 chosen = std::min(count, kNamed);
  std::partial_sort(
      order.begin(), order.begin() + chosen, order.begin() + count,
      [&](u32 a, u32 b) { return weight[a] != weight[b] ? weight[a] > weight[b] : a < b; });
  const std::span<const u32> top(order.data(), chosen);
  for (u32 &slot : named_) {
    if (slot != kNone && std::ranges::find(top, slot) == top.end()) {
      slot = kNone;
    }
  }
  // First those that had a place before, then the rest where there is room.
  for (const bool returning : {true, false}) {
    for (const u32 slot : top) {
      if (std::ranges::find(named_, slot) != named_.end()) {
        continue;
      }
      u32 &place = passes_[slot].place;
      if (returning && (place == kNone || named_[place] != kNone)) {
        continue;
      }
      if (!returning) {
        place = static_cast<u32>(std::ranges::find(named_, kNone) - named_.begin());
      }
      named_[place] = slot;
    }
  }
}

u32 FrameHistory::Nearest(f64 time) const noexcept {
  if (size_ == 0u) {
    return kNone;
  }
  u32 low = 0u;
  u32 high = size_ - 1u;
  while (low < high) {
    const u32 middle = (low + high) / 2u;
    if (At(middle).time < time) {
      low = middle + 1u;
    } else {
      high = middle;
    }
  }
  return low > 0u && time - At(low - 1u).time < At(low).time - time ? low - 1u : low;
}

f32 FrameHistory::Rest(const Frame &frame) const noexcept {
  f32 rest = frame.gpu_ms;
  for (const u32 slot : named_) {
    if (slot != kNone) {
      rest -= frame.passes[slot];
    }
  }
  return std::max(rest, 0.0f);
}

TimeSummary FrameHistory::Summarize(f32 Frame::*time) noexcept {
  if (size_ == 0u) {
    return {};
  }
  f64 total = 0.0;
  for (u32 i = 0u; i < size_; ++i) {
    scratch_[i] = At(i).*time;
    total += scratch_[i];
  }
  const u32 rank = static_cast<u32>(std::ceil(0.99 * size_)) - 1u;
  std::nth_element(&scratch_[0], &scratch_[rank], &scratch_[0] + size_);
  return {.average = static_cast<f32>(total / size_), .p99 = scratch_[rank]};
}

void FrameQueue::Push(const Entry &entry) noexcept {
  if (size_ == entries_.size()) {
    first_ = (first_ + 1u) % entries_.size();
    --size_;
  }
  entries_[(first_ + size_) % entries_.size()] = entry;
  ++size_;
}

std::optional<FrameQueue::Entry> FrameQueue::Take(std::optional<u64> measured) noexcept {
  const Entry entry = entries_[first_];
  if (size_ == 0u ||
      (size_ < entries_.size() && (!measured.has_value() || entry.frame > *measured))) {
    return std::nullopt;
  }
  first_ = (first_ + 1u) % entries_.size();
  --size_;
  return entry;
}

} // namespace mosaic::editor
