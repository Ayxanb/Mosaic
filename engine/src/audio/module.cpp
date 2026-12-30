#include <mosaic/audio/module.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/audio/audio_runtime.hpp>
#include <mosaic/audio/audio_settings.hpp>
#include <mosaic/audio/audio_system.hpp>
#include <mosaic/audio/components.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/modules/module.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include <filesystem>
#include <memory>

#include "audio_log.hpp"

namespace {

/* Player audio preferences persist in the app root directory. */
[[nodiscard]] std::filesystem::path AudioSettingsPath(const mosaic::App &app) {
  return mosaic::PathFromUtf8<std::filesystem::path>(app.AppRoot()) / "audio_settings.json";
}

mosaic::VoidResult RegisterAudioComponents(mosaic::serialize::TypeRegistry &types) {
  using namespace mosaic::serialize;
  constexpr u32 kSaved = kCompSnapshot | kCompReflectSerialize;
  MOSAIC_TRY(types.Register<mosaic::ecs::AudioSourceComponent>("audio_source", "Audio Source",
                                                               "Audio", kSaved));
  return types.Register<mosaic::ecs::AudioListenerComponent>("audio_listener", "Audio Listener",
                                                             "Audio", kSaved);
}

mosaic::VoidResult DeactivateAudio(mosaic::App &app) {
  if (auto *types = app.Query<mosaic::serialize::TypeRegistry>())
    types->UnregisterModule(mosaic::CurrentModuleId());
  if (auto *rt = app.Query<mosaic::ecs::EcsRuntime>())
    rt->UnregisterModule(mosaic::CurrentModuleId());
  if (auto *runtime = app.Query<mosaic::audio::Runtime>(); runtime && !app.AppRoot().empty()) {
    const auto settings = mosaic::audio::CurrentAudioSettings(*runtime);
    if (auto saved = mosaic::audio::SaveAudioSettings(settings, AudioSettingsPath(app)); !saved)
      MOSAIC_LOG_ERROR(mosaic::logcat::LogAudio, "Saving audio settings failed: {}",
                       saved.error().message);
  }
  app.RemoveResource<mosaic::audio::Runtime>();
  return {};
}

template <bool OpenDevice> mosaic::VoidResult ActivateAudio(mosaic::App &app) {
  if (auto *types = app.Query<mosaic::serialize::TypeRegistry>()) {
    if (auto registered = RegisterAudioComponents(*types); !registered) {
      types->UnregisterModule(mosaic::CurrentModuleId());
      return registered;
    }
  }
  mosaic::Result<mosaic::audio::Runtime *> emplaced = app.EmplaceResource<mosaic::audio::Runtime>();
  if (!emplaced) {
    /* The app already has a runtime that this module does not own. */
    if (auto *types = app.Query<mosaic::serialize::TypeRegistry>())
      types->UnregisterModule(mosaic::CurrentModuleId());
    return std::unexpected(std::move(emplaced.error()));
  }
  mosaic::audio::Runtime &runtime = **emplaced;
  if (auto *assets = app.Query<mosaic::Assets>())
    runtime.SetAssets(assets);

  if constexpr (OpenDevice) {
    if (auto opened = runtime.Initialize(); !opened)
      MOSAIC_LOG_WARN(mosaic::logcat::LogAudio, "{}; audio is silent", opened.error().message);
  }

  if (!app.AppRoot().empty()) {
    mosaic::audio::AudioSettings settings;
    if (auto loaded = mosaic::audio::LoadAudioSettings(settings, AudioSettingsPath(app));
        !loaded && loaded.error().category != mosaic::ErrorCategory::FileNotFound)
      MOSAIC_LOG_WARN(mosaic::logcat::LogAudio, "Ignoring audio settings: {}; using defaults",
                      loaded.error().message);
    mosaic::audio::ApplyAudioSettings(runtime, settings);
  }

  if (auto *rt = app.Query<mosaic::ecs::EcsRuntime>()) {
    if (auto registered = rt->RegisterSystem(std::make_unique<mosaic::audio::AudioUpdateSystem>());
        !registered) {
      (void)DeactivateAudio(app);
      return registered;
    }
  }
  return {};
}

} /* namespace */

namespace mosaic::audio {

[[nodiscard]] MOSAIC_AUDIO_API mosaic::ModuleDesc MakeAudioModuleDesc(bool open_device) {
  return mosaic::ModuleDesc{
      .id = "mosaic.audio",
      .version = mosaic::SemVer{1, 0, 0},
      .host_api = mosaic::HostApiRange(),
      .deps = {},
      .conflicts = {},
      .load_order = 250,
      .activate = open_device ? &ActivateAudio<true> : &ActivateAudio<false>,
      .deactivate = &DeactivateAudio,
  };
}

} /* namespace mosaic::audio */
