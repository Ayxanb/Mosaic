#pragma once

// Bridge between mosaic::App's stage schedule / service locator and
// mosaic::ecs::SystemScheduler, World, ResourceContext, and CommandBuffer.

#include <memory>
#include <utility>

#include <mosaic/app/app.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/ecs/command_buffer.hpp>
#include <mosaic/ecs/event_queue.hpp>
#include <mosaic/ecs/resource_context.hpp>
#include <mosaic/ecs/system.hpp>
#include <mosaic/ecs/system_scheduler.hpp>
#include <mosaic/ecs/world.hpp>

namespace mosaic::ecs {

/// Owns a World, scheduler, ResourceContext, CommandBuffer and EventQueue and drives them from an
/// App's schedule. Commands are flushed after every phase. Not thread-safe.
class MOSAIC_ECS_API EcsRuntime {
public:
  EcsRuntime() = default;
  ~EcsRuntime() { Detach(); }

  EcsRuntime(const EcsRuntime &) = delete;
  EcsRuntime &operator=(const EcsRuntime &) = delete;
  EcsRuntime(EcsRuntime &&) = delete;
  EcsRuntime &operator=(EcsRuntime &&) = delete;

  [[nodiscard]] World &GetWorld() noexcept { return world_; }
  [[nodiscard]] const World &GetWorld() const noexcept { return world_; }

  [[nodiscard]] SystemScheduler &Scheduler() noexcept { return scheduler_; }
  [[nodiscard]] const SystemScheduler &Scheduler() const noexcept { return scheduler_; }

  [[nodiscard]] ResourceContext &Resources() noexcept { return resources_; }
  [[nodiscard]] const ResourceContext &Resources() const noexcept { return resources_; }

  [[nodiscard]] CommandBuffer &Commands() noexcept { return commands_; }
  [[nodiscard]] const CommandBuffer &Commands() const noexcept { return commands_; }

  /// Frame events, also in Resources() once attached. Swapped at the start of every fixed step, so
  /// what is published in one step is readable until the next one ends.
  [[nodiscard]] EventQueue &Events() noexcept { return events_; }

  /// Registers a system owned by CurrentModuleId(); errors are those of
  /// SystemScheduler::Register(). The schedule is rebuilt before its next use.
  [[nodiscard]] VoidResult RegisterSystem(std::unique_ptr<System> system) {
    scheduler_built_ = false;
    return scheduler_.Register(std::move(system), CurrentModuleId());
  }

  /// Removes every system, resource and pending command the module registered. A no-op for
  /// permanent modules.
  void UnregisterModule(ModuleId module);

  /// Registers the realtime stages (if missing) and the systems that drive the ECS phases from
  /// app.MainSchedule(), and makes App services visible through Resources(). Stages map to phases
  /// as follows:
  ///
  /// - Physics: PreUpdate, PrePhysics, Physics, PostPhysics, after advancing the world tick
  /// - Update: Update, then PostUpdate
  /// - FrameUpdate: FrameUpdate
  /// - Render: PrepareRender
  ///
  /// Other phases, and the Render domain, are the caller's to run. The App must stay alive and
  /// unmoved until Detach(), its Shutdown(), or this runtime's destruction. Fails with
  /// InvalidArgument when already attached, or with the schedule's error.
  [[nodiscard]] VoidResult AttachTo(App &app);
  /// Removes the schedule systems and unbinds App services; safe to call repeatedly.
  void Detach() noexcept;

  /// Builds the scheduler now and returns its error.
  [[nodiscard]] VoidResult Rebuild();

private:
  [[nodiscard]] VoidResult EnsureBuilt();
  [[nodiscard]] VoidResult RunPhase(App &app, SystemPhase phase);

  World world_;
  SystemScheduler scheduler_;
  ResourceContext resources_;
  CommandBuffer commands_;
  EventQueue events_;
  ScopedScheduleAttachment attachment_;
  bool scheduler_built_ = false;
};

} // namespace mosaic::ecs
