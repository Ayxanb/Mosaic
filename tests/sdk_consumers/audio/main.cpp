/* Mixes silence through an offline audio runtime from an installed SDK; no sound device. */

#include <array>

#include <mosaic/audio/audio_runtime.hpp>

int main() {
  mosaic::audio::Runtime runtime;
  if (!runtime.Initialize({.output = mosaic::audio::AudioOutput::Offline}))
    return 1;
  std::array<f32, 256u * mosaic::audio::kOfflineChannels> mix{};
  const bool rendered = runtime.Render(mix) == 256u;
  runtime.Shutdown();
  return rendered ? 0 : 2;
}
