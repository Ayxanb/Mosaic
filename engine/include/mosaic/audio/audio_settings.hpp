#pragma once

// Player-facing audio preferences (master + per-bus volume/mute).

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/base/reflect.hpp>

namespace mosaic::audio {
struct Runtime;

struct AudioSettings {
  f32 master_volume = 1.0f;
  bool master_muted = false;
  f32 music_volume = 1.0f;
  bool music_muted = false;
  f32 sfx_volume = 1.0f;
  bool sfx_muted = false;
  f32 ui_volume = 1.0f;
  bool ui_muted = false;
};

/// Applies the settings to the mixer.
MOSAIC_AUDIO_API void ApplyAudioSettings(Runtime &runtime, const AudioSettings &settings);

/// Reads the current preferences back from the mixer.
MOSAIC_AUDIO_API AudioSettings CurrentAudioSettings(const Runtime &runtime);

/// Writes JSON, replacing the file atomically.
[[nodiscard]] MOSAIC_AUDIO_API VoidResult SaveAudioSettings(const AudioSettings &settings,
                                                            PathArg path);
/// Fails with FileNotFound when nothing was saved and ParseFailure for an invalid file; `settings`
/// is then unchanged.
[[nodiscard]] MOSAIC_AUDIO_API VoidResult LoadAudioSettings(AudioSettings &settings, PathArg path);

} // namespace mosaic::audio

MOSAIC_REFLECT_BEGIN(mosaic::audio::AudioSettings)
MOSAIC_REFLECT_FIELD(master_volume)
MOSAIC_REFLECT_FIELD(master_muted)
MOSAIC_REFLECT_FIELD(music_volume)
MOSAIC_REFLECT_FIELD(music_muted)
MOSAIC_REFLECT_FIELD(sfx_volume)
MOSAIC_REFLECT_FIELD(sfx_muted)
MOSAIC_REFLECT_FIELD(ui_volume)
MOSAIC_REFLECT_FIELD(ui_muted)
MOSAIC_REFLECT_END()
