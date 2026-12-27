#pragma once

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/rhi/types.hpp>

namespace mosaic::editor {

/// Average and 99th percentile in milliseconds.
struct TimeSummary {
  f32 average = 0.0f;
  f32 p99 = 0.0f;
};

/// The frame and GPU pass times of the last seconds, in memory of fixed size: recording allocates
/// nothing. Passes are known by name and keep a slot while a frame that has them is held.
class FrameHistory {
public:
  static constexpr u32 kCapacity = 2400u; ///< Ten seconds at 240 frames per second.
  static constexpr f64 kSeconds = 10.0;
  static constexpr u32 kPasses = 48u;
  static constexpr u32 kNamed = 8u;
  static constexpr u32 kNone = U32_MAX;

  struct Frame {
    f64 time = 0.0; ///< When it ended, in seconds of recorded frames.
    f32 frame_ms = 0.0f;
    f32 cpu_ms = 0.0f;
    f32 gpu_ms = 0.0f; ///< All passes together.
    std::array<f32, kPasses> passes{};
  };

  FrameHistory();

  /// Adds a frame and drops those that are too old. A pass that occurs twice counts once, with both
  /// times. Passes beyond kPasses only count in gpu_ms.
  void Record(f32 frame_ms, f32 cpu_ms, std::span<const rhi::GpuPassTiming> passes) noexcept;

  [[nodiscard]] u32 Size() const noexcept { return size_; }
  /// 0 is the oldest. `index` must be below Size().
  [[nodiscard]] const Frame &At(u32 index) const noexcept {
    return frames_[(first_ + index) % kCapacity];
  }
  /// How many frames were recorded before At(0).
  [[nodiscard]] u64 Dropped() const noexcept { return recorded_ - size_; }
  /// The frame closest to `time`; kNone without frames.
  [[nodiscard]] u32 Nearest(f64 time) const noexcept;

  /// Whether a held frame has the pass in `slot`.
  [[nodiscard]] bool HasPass(u32 slot) const noexcept;
  [[nodiscard]] std::string_view PassName(u32 slot) const noexcept;
  /// Milliseconds per frame over all held frames.
  [[nodiscard]] f32 PassAverage(u32 slot) const noexcept;
  /// The slots of the passes that take the most time, kNone where there are fewer. A pass stays at
  /// its place while it belongs to them, so the place can stand for a color.
  [[nodiscard]] const std::array<u32, kNamed> &Named() const noexcept { return named_; }
  /// Time of a frame that is in no named pass.
  [[nodiscard]] f32 Rest(const Frame &frame) const noexcept;

  /// Over all held frames, of one of the times of Frame. Reuses memory of the history.
  [[nodiscard]] TimeSummary Summarize(f32 Frame::*time) noexcept;

private:
  struct Pass {
    rhi::GpuPassTiming label{};
    f64 total = 0.0;    // over the held frames
    u64 last_seen = 0u; // the frame's number, from 1
    u32 place = kNone;  // in named_, now or the last time
  };

  // The slot of a pass, taking a free one for a new name; kNone when all are in use.
  [[nodiscard]] u32 SlotOf(const char *name, u32 expected) noexcept;
  void DropOldest() noexcept;
  void ChooseNamed() noexcept;

  std::unique_ptr<Frame[]> frames_{};
  std::unique_ptr<f32[]> scratch_{};
  std::array<Pass, kPasses> passes_{};
  std::array<u32, kNamed> named_{};
  u32 first_ = 0u;
  u32 size_ = 0u;
  u64 recorded_ = 0u;
  f64 time_ = 0.0;
};

/// The times of a frame that wait for those of its GPU passes, which arrive a few frames later.
class FrameQueue {
public:
  struct Entry {
    u64 frame = 0u;
    f32 frame_ms = 0.0f;
    f32 cpu_ms = 0.0f;
  };

  /// Drops the oldest entry when full; take entries before that.
  void Push(const Entry &entry) noexcept;
  /// The oldest entry if it is of the frame `measured` or an earlier one, or if there is no room
  /// for another, as when the device measures nothing.
  [[nodiscard]] std::optional<Entry> Take(std::optional<u64> measured) noexcept;
  void Clear() noexcept { size_ = 0u; }

private:
  std::array<Entry, 8> entries_{};
  u32 first_ = 0u;
  u32 size_ = 0u;
};

} // namespace mosaic::editor
