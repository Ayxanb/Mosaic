#pragma once

// The runtime registers the initialized service as a capability.

#include <mosaic/audio/audio_runtime.hpp>
#include <mosaic/audio/components.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/system_scheduler.hpp>

#include <glm/glm.hpp>

namespace mosaic::ecs {
class World;
}

namespace mosaic::audio {

/// PrepareRender system calling Runtime::Update. The listener is the first active
/// AudioListenerComponent with a transform; otherwise an entity whose name contains
/// "audiolistener", "listener" or "camera", in that order; otherwise the origin facing -Z.
struct MOSAIC_AUDIO_API AudioUpdateSystem final : ecs::System {
  [[nodiscard]] ecs::SystemDescription Describe() const override;
  void Execute(ecs::SystemContext &ctx) override;
};

} // namespace mosaic::audio
