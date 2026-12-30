#pragma once

// Audio-owned components.

#include <mosaic/base/defines.hpp>
#include <mosaic/base/reflect.hpp>

#include <string>

namespace mosaic::ecs {

/// Mix bus a source routes through. The master volume applies on top and is not selectable.
enum class AudioBus : u8 { Music = 0, SFX = 1, UI = 2 };

/// Sound attached to an entity; it owns no mixer state. `path` is a virtual asset path. auto_play
/// starts it once; removing the component stops it. Changing path, bus, spatial or stream restarts
/// it.
struct AudioSourceComponent {
  /// Virtual asset path read through the runtime's Assets store. Components own no mixer state.
  std::string path;
  f32 gain = 1.0f;
  f32 pitch = 1.0f;
  f32 max_distance = 20.0f;
  bool loop = false;
  bool spatial = true;
  bool auto_play = true;
  bool stream = false;
  AudioBus bus = AudioBus::SFX;
  /// 0 is unobstructed, 1 fully occluded (low-passed and attenuated).
  f32 occlusion = 0.0f;
};

/// Marks the listening entity. `gain` scales everything it hears.
struct AudioListenerComponent {
  bool active = true;
  f32 gain = 1.0f;
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_ENUM(::mosaic::ecs::AudioBus, Music, SFX, UI)

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::AudioSourceComponent)
MOSAIC_REFLECT_FIELD_META(path, .asset = "sound")
MOSAIC_REFLECT_FIELD_META(gain, .min = 0.0)
MOSAIC_REFLECT_FIELD_META(pitch, .min = 0.0)
MOSAIC_REFLECT_FIELD_META(max_distance, .min = 0.0)
MOSAIC_REFLECT_FIELD(loop)
MOSAIC_REFLECT_FIELD(spatial)
MOSAIC_REFLECT_FIELD(auto_play)
MOSAIC_REFLECT_FIELD(stream)
MOSAIC_REFLECT_FIELD(bus)
MOSAIC_REFLECT_FIELD_META(occlusion, .min = 0.0, .max = 1.0)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::AudioListenerComponent)
MOSAIC_REFLECT_FIELD(active)
MOSAIC_REFLECT_FIELD_META(gain, .min = 0.0)
MOSAIC_REFLECT_END()
