#pragma once

/* Per-voice miniaudio node that muffles an occluded source: two cascaded one-pole low-passes plus
   attenuation. The mixer callback reads only the atomic target and fixed-size state, so changing
   the occlusion never locks or allocates. */

#include <mosaic/base/defines.hpp>

#include "miniaudio.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>

namespace mosaic::audio {

/* Cutoff sweeps exponentially from kOpenCutoffHz (occlusion 0) to kOccludedCutoffHz (1). */
inline constexpr f32 kOpenCutoffHz = 20000.0f;
inline constexpr f32 kOccludedCutoffHz = 800.0f;
inline constexpr f32 kOccludedGain = 0.5f;

[[nodiscard]] inline f32 SanitizeOcclusion(f32 value) noexcept {
  return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : 0.0f;
}

struct OcclusionNode {
  ma_node_base base; /* must stay the first member: miniaudio addresses the node through it */
  std::atomic<f32> target{0.0f};
  f32 current = 0.0f;
  u32 channels = 0;
  f32 sample_rate = 0.0f;
  f32 first[MA_MAX_CHANNELS] = {};
  f32 second[MA_MAX_CHANNELS] = {};
  bool initialized = false;

  OcclusionNode() = default;
  OcclusionNode(const OcclusionNode &) = delete;
  OcclusionNode &operator=(const OcclusionNode &) = delete;
  ~OcclusionNode() { Uninitialize(); }

  [[nodiscard]] ma_result Initialize(ma_engine &engine, f32 occlusion) {
    channels = ma_engine_get_channels(&engine);
    sample_rate = static_cast<f32>(ma_engine_get_sample_rate(&engine));
    current = SanitizeOcclusion(occlusion);
    target.store(current, std::memory_order_relaxed);
    static const ma_node_vtable vtable = {&Process, nullptr, 1, 1, 0};
    ma_node_config config = ma_node_config_init();
    config.vtable = &vtable;
    config.pInputChannels = &channels;
    config.pOutputChannels = &channels;
    const ma_result result =
        ma_node_init(ma_engine_get_node_graph(&engine), &config, nullptr, &base);
    initialized = result == MA_SUCCESS;
    return result;
  }

  void Uninitialize() noexcept {
    if (initialized)
      ma_node_uninit(&base, nullptr);
    initialized = false;
  }

  void SetOcclusion(f32 occlusion) noexcept {
    target.store(SanitizeOcclusion(occlusion), std::memory_order_relaxed);
  }

private:
  static void Process(ma_node *node, const float **in, ma_uint32 *, float **out,
                      ma_uint32 *frame_count) {
    auto &self = *reinterpret_cast<OcclusionNode *>(node);
    const f32 goal = self.target.load(std::memory_order_relaxed);
    const u32 frames = *frame_count;
    const u32 channels = self.channels;
    const float *src = in[0];
    float *dst = out[0];
    if (!frames)
      return;
    if (goal == 0.0f && self.current == 0.0f) {
      std::copy_n(src, static_cast<std::size_t>(frames) * channels, dst);
      /* Keep the filter primed so that engaging it later does not click. */
      for (u32 c = 0; c < channels; ++c)
        self.first[c] = self.second[c] = src[static_cast<std::size_t>(frames - 1) * channels + c];
      return;
    }
    /* Ramp to the new value across one block to avoid zipper noise. */
    const f32 step = (goal - self.current) / static_cast<f32>(frames);
    if (step == 0.0f) {
      const f32 cutoff =
          std::min(kOpenCutoffHz * std::pow(kOccludedCutoffHz / kOpenCutoffHz, self.current),
                   0.45f * self.sample_rate);
      const f32 alpha = 1.0f - std::exp(-6.2831853f * cutoff / self.sample_rate);
      const f32 gain = 1.0f - (1.0f - kOccludedGain) * self.current;
      for (u32 f = 0; f < frames; ++f) {
        for (u32 c = 0; c < channels; ++c) {
          const std::size_t i = static_cast<std::size_t>(f) * channels + c;
          self.first[c] += alpha * (src[i] - self.first[c]);
          self.second[c] += alpha * (self.first[c] - self.second[c]);
          dst[i] = self.second[c] * gain;
        }
      }
      return;
    }
    for (u32 f = 0; f < frames; ++f) {
      self.current += step;
      const f32 cutoff =
          std::min(kOpenCutoffHz * std::pow(kOccludedCutoffHz / kOpenCutoffHz, self.current),
                   0.45f * self.sample_rate);
      const f32 alpha = 1.0f - std::exp(-6.2831853f * cutoff / self.sample_rate);
      const f32 gain = 1.0f - (1.0f - kOccludedGain) * self.current;
      for (u32 c = 0; c < channels; ++c) {
        const std::size_t i = static_cast<std::size_t>(f) * channels + c;
        self.first[c] += alpha * (src[i] - self.first[c]);
        self.second[c] += alpha * (self.first[c] - self.second[c]);
        dst[i] = self.second[c] * gain;
      }
    }
    self.current = goal;
  }
};

} /* namespace mosaic::audio */
