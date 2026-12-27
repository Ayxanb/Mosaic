#include <mosaic/audio/audio_settings.hpp>
#include <mosaic/audio/audio_system.hpp>
#include <mosaic/audio/components.hpp>
#include <mosaic/core/json_reflect.hpp>

namespace mosaic::audio {

void ApplyAudioSettings(Runtime &runtime, const AudioSettings &settings) {
  runtime.SetMasterVolume(settings.master_volume);
  runtime.SetMasterMuted(settings.master_muted);
  runtime.SetBusVolume(ecs::AudioBus::Music, settings.music_volume);
  runtime.SetBusMuted(ecs::AudioBus::Music, settings.music_muted);
  runtime.SetBusVolume(ecs::AudioBus::SFX, settings.sfx_volume);
  runtime.SetBusMuted(ecs::AudioBus::SFX, settings.sfx_muted);
  runtime.SetBusVolume(ecs::AudioBus::UI, settings.ui_volume);
  runtime.SetBusMuted(ecs::AudioBus::UI, settings.ui_muted);
}

AudioSettings CurrentAudioSettings(const Runtime &runtime) {
  AudioSettings s;
  s.master_volume = runtime.GetMasterVolume();
  s.master_muted = runtime.IsMasterMuted();
  s.music_volume = runtime.GetBusVolume(ecs::AudioBus::Music);
  s.music_muted = runtime.IsBusMuted(ecs::AudioBus::Music);
  s.sfx_volume = runtime.GetBusVolume(ecs::AudioBus::SFX);
  s.sfx_muted = runtime.IsBusMuted(ecs::AudioBus::SFX);
  s.ui_volume = runtime.GetBusVolume(ecs::AudioBus::UI);
  s.ui_muted = runtime.IsBusMuted(ecs::AudioBus::UI);
  return s;
}

VoidResult SaveAudioSettings(const AudioSettings &settings, PathArg path) {
  return core::SaveJson(settings, std::move(path));
}

VoidResult LoadAudioSettings(AudioSettings &settings, PathArg path) {
  return core::LoadJson(settings, std::move(path));
}

} /* namespace mosaic::audio */
