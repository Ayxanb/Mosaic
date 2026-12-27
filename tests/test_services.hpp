#pragma once
#if defined(MOSAIC_ENABLE_AUDIO) && MOSAIC_ENABLE_AUDIO
#include <mosaic/audio/audio_runtime.hpp>
#endif
#if defined(MOSAIC_ENABLE_PHYSICS) && MOSAIC_ENABLE_PHYSICS
#include <mosaic/physics/scene.hpp>
#endif

#if defined(MOSAIC_ENABLE_PHYSICS) && MOSAIC_ENABLE_PHYSICS
inline mosaic::physics::Scene &TestPhysics() {
  static mosaic::physics::Scene scene;
  return scene;
}
#endif
#if defined(MOSAIC_ENABLE_AUDIO) && MOSAIC_ENABLE_AUDIO
inline mosaic::audio::Runtime &TestAudio() {
  static mosaic::audio::Runtime mixer;
  return mixer;
}
#endif
