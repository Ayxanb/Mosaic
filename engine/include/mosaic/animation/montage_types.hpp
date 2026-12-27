#pragma once

// Notify stream entry, montage descriptor, and per-slot runtime state. Split out from montage.hpp
// so that AnimGraphContext (anim_graph.hpp) can store the slots inline without pulling in the
// montage free-function API or creating an include cycle.

#include <mosaic/base/defines.hpp>

#include <string>
#include <vector>

namespace mosaic::animation {

/// One fired notify. Events authored on a clip and cues registered on a montage slot arrive in the
/// same stream (AnimGraphContext::notifies).
struct AnimNotify {
  std::string name;    // e.g. "footstep", "hit_frame"
  std::string payload; // clip event data ("" for montage cues)
  std::string clip;    // clip that was playing
  std::string slot;    // montage slot ("" when fired by the graph)
  f32 time = 0.0f;     // authored time in the clip, seconds
};

/// A cue registered on a playing montage with AddMontageNotify.
struct MontageCue {
  std::string name;
  f32 trigger_time = 0.0f;
  bool fired = false;
};

struct MontageDesc {
  std::string clip; // clip name in the entity's clip library
  std::string slot; // bone mask name ("" = full body)
  f32 blend_in = 0.1f;
  f32 blend_out = 0.15f;
  f32 play_rate = 1.0f;
  bool loop = false;
};

struct MontageSlot {
  MontageDesc desc;
  f32 time = 0.0f;          // playback time within the clip
  f32 blend_elapsed = 0.0f; // time into blend-in or blend-out
  bool active = false;
  bool stopping = false; // blending out
  std::vector<MontageCue> cues;
};

} // namespace mosaic::animation
