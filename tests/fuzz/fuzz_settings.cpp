#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>

#include <mosaic/core/cvar.hpp>
#if defined(MOSAIC_FUZZ_HAS_AUDIO)
#include <mosaic/audio/audio_settings.hpp>
#endif

#include "fuzz_mutator.hpp"
#include "fuzz_temp_file.hpp"

namespace {

/* Console variables and audio settings: small JSON files in the user's save folder. */
void FuzzSettingsBytes(std::span<const std::uint8_t> bytes) {
  static const mosaic::fuzz::TempDir dir;
  const std::filesystem::path path = dir.Write("settings.json", bytes);
  mosaic::cvar::CVarRegistry cvars;
  (void)cvars.Register<bool>("r.vsync", "Vertical sync", "Fuzz", true, false, true);
  (void)cvars.Register<i32>("r.width", "Width", "Fuzz", 1280, 1, 16384);
  (void)cvars.Register<f32>("r.gamma", "Gamma", "Fuzz", 2.2f, 1.0f, 3.0f);
  (void)cvars.Register<f64>("sim.scale", "Scale", "Fuzz", 1.0, 0.0,
                            std::numeric_limits<f64>::max());
  (void)cvars.Register<std::string>("net.name", "Name", "Fuzz", "player", {}, {});
  (void)cvars.LoadFromFile(path);
#if defined(MOSAIC_FUZZ_HAS_AUDIO)
  mosaic::audio::AudioSettings settings;
  (void)mosaic::audio::LoadAudioSettings(settings, path);
#endif
}

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzSettingsBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  mosaic::fuzz::RunTextCorpusOnce(
      0x53455454494E4753ull,
      {R"({"r.vsync":"false","r.width":"1920","r.gamma":"1.8","sim.scale":"1e3","net.name":"Ada"})",
       R"({"master_volume":0.5,"master_muted":true,"music_volume":0.25,"sfx_volume":1,"ui_muted":false})"},
      320u, FuzzSettingsBytes);
#endif
  return 0;
}
