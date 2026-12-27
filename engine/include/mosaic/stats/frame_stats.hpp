#pragma once

// Frame metrics: per-frame counters and timings, plus a rolling frame-time
// histogram. Both are plain values; the application owns them, typically
// FrameStats as an App resource. Neither type is synchronized.

#include <mosaic/base/defines.hpp>

#include <array>

namespace mosaic::stats {

/// Why a frame has no shadow maps, for hosts that report it.
enum class ShadowSkip : u32 {
  RENDERED,           // shadows were rendered
  NO_TARGETS,         // render targets missing
  NO_LIGHTS,          // gpu_lights null or gpu_light_count == 0
  NO_OPAQUE_GEOMETRY, // visibility produced zero opaque batches
  INVALID_PSO,        // shadow pipeline failed to build (shader missing?)
  NO_CASTERS,         // lights exist but none cast shadows into an atlas
};

MOSAIC_INLINE const char *ToString(ShadowSkip s) noexcept {
  switch (s) {
  case ShadowSkip::RENDERED:
    return "rendered";
  case ShadowSkip::NO_TARGETS:
    return "no render targets";
  case ShadowSkip::NO_LIGHTS:
    return "no lights in context";
  case ShadowSkip::NO_OPAQUE_GEOMETRY:
    return "no opaque batches (objects skipped?)";
  case ShadowSkip::INVALID_PSO:
    return "shadow PSO invalid";
  case ShadowSkip::NO_CASTERS:
    return "no shadow-casting lights";
  }
  return "unknown";
}

/// Metrics for one frame, filled by the application: the engine modules do not write it.
struct FrameStats {
  /// CPU timings in milliseconds.
  f32 cpu_frame_ms = 0.0f;
  f32 cpu_update_ms = 0.0f;
  f32 cpu_scheduler_ms = 0.0f;
  f32 cpu_visibility_ms = 0.0f;
  f32 cpu_render_ms = 0.0f;

  /// GPU timings in milliseconds; 0 means not measured.
  f32 gpu_shadow_ms = 0.0f;
  f32 gpu_geometry_ms = 0.0f;
  f32 gpu_compose_ms = 0.0f;

  /// Per-pass GPU times, typically resolved frames-in-flight frames late. Overlapping queues can
  /// make them sum to more than the frame time.
  struct GpuPassTiming {
    char name[40] = {};
    f32 ms = 0.0f;
  };
  static constexpr u32 MAX_GPU_PASS_TIMINGS = 32;
  GpuPassTiming gpu_passes[MAX_GPU_PASS_TIMINGS];
  u32 gpu_pass_count = 0;

  /// Geometry counters.
  u32 draw_calls = 0;
  u32 instances = 0;
  u32 triangles = 0;
  u32 batches_culled = 0;

  /// Objects dropped before reaching a batch; non-zero values usually mean assets are not loaded
  /// yet.
  u32 objects_submitted = 0;   // handed to drawing, before any culling
  u32 objects_skipped = 0;     // total dropped (hidden + no_mesh + no_mat)
  u32 objects_no_mesh = 0;     // dropped: invalid mesh entity / geometry
  u32 objects_no_material = 0; // dropped: invalid material / pipeline

  /// Objects fed to the draw-item build, and whether a spatial index pre-culled them.
  u32 objects_considered = 0;
  bool spatial_index_active = false;

  /// GPU queue submit calls this frame.
  u32 queue_submits = 0;

  /// Device-local GPU memory against its budget; a level, so ResetCounters keeps it.
  f32 gpu_mem_device_used_mb = 0.0f;
  f32 gpu_mem_device_budget_mb = 0.0f;

  /// RHI device API version.
  u8 rhi_api_major = 0;
  u8 rhi_api_minor = 0;

  /// Scene-level counters.
  u32 lights_total = 0;
  u32 lights_shadowed = 0;
  u32 shadow_count = 0; // total shadow maps rendered (cascades + spot + cube)
  u32 entities_total = 0;
  ShadowSkip shadow_skip = ShadowSkip::RENDERED; // why shadows were skipped

  /// Zeroes the per-frame counters; timings, memory and API version are kept.
  MOSAIC_INLINE void ResetCounters() noexcept {
    draw_calls = instances = triangles = batches_culled = 0;
    objects_submitted = objects_skipped = objects_no_mesh = objects_no_material = 0;
    objects_considered = 0;
    spatial_index_active = false;
    queue_submits = 0;
    lights_total = lights_shadowed = shadow_count = entities_total = 0;
    shadow_skip = ShadowSkip::RENDERED;
  }
};

/// Times in milliseconds over the retained window; budget_overruns counts since the last Reset.
struct FrameTimePercentiles {
  f32 avg_ms = 0.0f;
  f32 min_ms = 0.0f;
  f32 max_ms = 0.0f;
  f32 p50_ms = 0.0f;
  f32 p95_ms = 0.0f;
  f32 p99_ms = 0.0f;
  f32 fps = 0.0f;
  u32 sample_count = 0u;
  u64 budget_overruns = 0u;
};

/// Rolling window of the last kHistoryCapacity frame times. Not synchronized.
class MOSAIC_STATS_API FrameTimeHistory {
public:
  static constexpr u32 kHistoryCapacity = 240u;

  /// Adds a sample; values above budget_ms count as overruns.
  void PushFrameMs(f32 frame_ms, f32 budget_ms = 16.6667f) noexcept;
  /// Percentiles are linearly interpolated; all zero without samples. Sorts a stack copy of the
  /// window.
  [[nodiscard]] FrameTimePercentiles ComputePercentiles() const noexcept;
  void Reset() noexcept;

private:
  std::array<f32, kHistoryCapacity> samples_{};
  u32 write_index_ = 0u;
  u32 count_ = 0u;
  u64 budget_overruns_ = 0u;
};

} // namespace mosaic::stats
