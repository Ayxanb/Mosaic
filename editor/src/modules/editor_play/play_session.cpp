#include "modules/editor_play/play_session.hpp"

#include <mosaic/app/app.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/audio/audio_runtime.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/physics/scene.hpp>

#include "modules/editor_core/project.hpp"
#include "modules/editor_core/scene_document.hpp"

namespace mosaic::editor {

namespace {

MOSAIC_LOG_CATEGORY(LogPlay, "Play", ::mosaic::logging::Priority::Info);

// The length of a step before a host has told the App its own.
constexpr f64 kDefaultStep = 1.0 / 60.0;

[[nodiscard]] SceneDocument &Document(App &app) { return *app.Query<SceneDocument>(); }

[[nodiscard]] Error NotPaused() {
  return Error{ErrorCategory::InvalidArgument, "the scene is not paused"};
}

} // namespace

VoidResult PlaySession::Start() {
  SceneDocument &document = Document(app_);
  ecs::EcsRuntime &runtime = document.Runtime();
  // A schedule that cannot be built would end the program from inside a frame.
  MOSAIC_TRY(runtime.Rebuild());
  MOSAIC_TRY(document.BeginPlay([this] { Release(); }));
  if (auto *audio = app_.Query<audio::Runtime>()) {
    // Setting the store again forgets sounds that have changed or could not be found.
    audio->SetAssets(nullptr);
    audio->SetAssets(&app_.Query<ProjectManager>()->Content());
    if (const VoidResult opened = audio->Initialize(); !opened) {
      MOSAIC_LOG_WARN(LogPlay, "{}; the scene plays without sound", opened.error().message);
    }
    audio->SetOutputEnabled(true);
  }
  if (VoidResult attached = runtime.AttachTo(app_); !attached) {
    document.EndPlay();
    return attached;
  }
  return {};
}

void PlaySession::Stop() { Document(app_).EndPlay(); }

VoidResult PlaySession::SetPaused(bool paused) {
  SceneDocument &document = Document(app_);
  if (document.Play() == PlayMode::Editing) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "the scene is not playing"});
  }
  if (paused == (document.Play() == PlayMode::Paused)) {
    return {};
  }
  if (paused) {
    document.Runtime().Detach();
  } else {
    MOSAIC_TRY(document.Runtime().AttachTo(app_));
  }
  if (auto *audio = app_.Query<audio::Runtime>()) {
    audio->SetOutputEnabled(!paused);
  }
  document.SetPaused(paused);
  return {};
}

VoidResult PlaySession::Step() {
  SceneDocument &document = Document(app_);
  if (document.Play() != PlayMode::Paused) {
    return std::unexpected(NotPaused());
  }
  MOSAIC_TRY(document.Runtime().AttachTo(app_));
  const f64 step = app_.FixedDeltaSeconds();
  VoidResult stepped = app_.RunStages(StageCadence::Fixed, step > 0.0 ? step : kDefaultStep);
  document.Runtime().Detach();
  return stepped;
}

void PlaySession::Release() {
  ecs::EcsRuntime &runtime = Document(app_).Runtime();
  runtime.Detach();
  // Both may still name entities of the world that goes away.
  runtime.Commands().Clear();
  runtime.Events().Clear();
  if (auto *physics = app_.Query<physics::Scene>()) {
    physics->ResetWorld(runtime.GetWorld());
  }
  if (auto *audio = app_.Query<audio::Runtime>()) {
    audio->Shutdown();
  }
}

} // namespace mosaic::editor
