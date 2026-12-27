#include <mosaic/ecs/ecs_runtime.hpp>

#include <mosaic/app/schedule.hpp>
#include <mosaic/ecs/system_context.hpp>

namespace mosaic::ecs {

VoidResult EcsRuntime::Rebuild() {
  VoidResult res = scheduler_.Build();
  if (!res) {
    scheduler_built_ = false;
    return res;
  }
  scheduler_built_ = true;
  return {};
}

VoidResult EcsRuntime::EnsureBuilt() {
  if (scheduler_built_) {
    return {};
  }
  return Rebuild();
}

VoidResult EcsRuntime::RunPhase(App &app, SystemPhase phase) {
  SystemContext ctx{
      .world = &world_,
      .commands = commands_,
      .resources = resources_,
      .dt = static_cast<f32>(app.LastDeltaSeconds()),
      .fixed_dt = static_cast<f32>(app.FixedDeltaSeconds()),
      .fixed_alpha = static_cast<f32>(app.FixedAlpha()),
      .frame = app.StepCount(),
      .domain = SystemDomain::Simulation,
      .last_run_tick = 0u,
      .current_tick = world_.CurrentTick(),
      .deterministic = app.SerialMode(),
  };

  VoidResult res = scheduler_.Run(SystemDomain::Simulation, phase, ctx);
  if (!res) {
    return res;
  }
  commands_.Flush(world_);
  return {};
}

void EcsRuntime::UnregisterModule(ModuleId module) {
  scheduler_.UnregisterModule(module);
  commands_.ClearForModule(module);
  resources_.RemoveModule(module);
  events_.ClearForModule(module);
  scheduler_built_ = false;
}

void EcsRuntime::Detach() noexcept {
  attachment_.Release();
  resources_.Remove<EventQueue>();
  resources_.BindServices(nullptr, nullptr);
}

VoidResult EcsRuntime::AttachTo(App &app) {
  if (attachment_.IsAttached()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "EcsRuntime is already attached to an App"});
  }
  Schedule &schedule = app.MainSchedule();
  MOSAIC_TRY(RegisterRealtimeStages(schedule));

  /* Unregisters what was added if a later step fails. */
  ScopedScheduleAttachment attachment(schedule);
  const auto add_phase = [this, &attachment](std::string_view stage, std::string_view name,
                                             SystemPhase phase) {
    return attachment.AddSystem(stage, name, [this, phase](App &a) -> VoidResult {
      MOSAIC_TRY(EnsureBuilt());
      return RunPhase(a, phase);
    });
  };

  MOSAIC_TRY(attachment.AddSystem("Physics", "mosaic.ecs.physics", [this](App &a) -> VoidResult {
    MOSAIC_TRY(EnsureBuilt());
    world_.AdvanceTick();
    events_.SwapBuffers();
    for (const SystemPhase phase : {SystemPhase::PreUpdate, SystemPhase::PrePhysics,
                                    SystemPhase::Physics, SystemPhase::PostPhysics}) {
      MOSAIC_TRY(RunPhase(a, phase));
    }
    return {};
  }));
  MOSAIC_TRY(add_phase("Update", "mosaic.ecs.update", SystemPhase::Update));
  MOSAIC_TRY(add_phase("Update", "mosaic.ecs.post_update", SystemPhase::PostUpdate));
  MOSAIC_TRY(add_phase("FrameUpdate", "mosaic.ecs.frame_update", SystemPhase::FrameUpdate));
  MOSAIC_TRY(add_phase("Render", "mosaic.ecs.prepare_render", SystemPhase::PrepareRender));
  MOSAIC_TRY(schedule.Compile());

  attachment_ = std::move(attachment);
  resources_.Set(&events_);
  resources_.BindServices(
      [](const void *owner, TypeId type) noexcept -> void * {
        return static_cast<const App *>(owner)->QueryById(type);
      },
      &app);
  return {};
}

} /* namespace mosaic::ecs */
