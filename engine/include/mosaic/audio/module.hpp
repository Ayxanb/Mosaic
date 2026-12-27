#pragma once

// Public module descriptor entry point for Mosaic's miniaudio-backed audio module.

#include <mosaic/base/defines.hpp>
#include <mosaic/modules/module.hpp>

namespace mosaic::audio {

/// Module "mosaic.audio": adds an audio::Runtime resource, keeping preferences in
/// audio_settings.json under the app root, and registers the audio components and update system. A
/// device that fails to open leaves the runtime silent. With open_device false it stays closed
/// until the application calls Runtime::Initialize.
[[nodiscard]] MOSAIC_AUDIO_API mosaic::ModuleDesc MakeAudioModuleDesc(bool open_device = true);

} // namespace mosaic::audio
