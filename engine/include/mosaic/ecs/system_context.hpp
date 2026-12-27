#pragma once

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/command_buffer.hpp>
#include <mosaic/ecs/ecs.hpp>
#include <mosaic/ecs/resource_context.hpp>

namespace mosaic::ecs {

class World;

/// Per-execution data handed to System::Execute().
struct SystemContext {
  /// Never null in the Simulation domain. Null in the Render domain: render systems work on frozen
  /// render data, not live simulation state.
  World *world;
  CommandBuffer &commands;
  ResourceContext &resources;
  /// Seconds. Under EcsRuntime, App::LastDeltaSeconds(): the fixed step or the frame time, by
  /// stage.
  f32 dt = 0.0f;
  f32 fixed_dt = 0.0f;
  /// Interpolation factor in [0, 1] for systems that blend fixed-step pose history to the render
  /// clock.
  f32 fixed_alpha = 1.0f;
  /// Set by the caller of the scheduler; EcsRuntime passes App::StepCount().
  u64 frame = 0;
  SystemDomain domain = SystemDomain::Simulation;
  /// World tick when this system's previous execution ended (0 on the first), set by
  /// SystemScheduler::Run(). Pass it to `world->View<..., Changed<T>>(ctx.last_run_tick)`: every
  /// later write matches once, and the system's own writes do not.
  u32 last_run_tick = 0u;
  /// World tick at the start of this execution; 0 without a world.
  u32 current_tick = 0u;
  /// Asks for reproducible execution: the scheduler stops running systems in parallel, and systems
  /// with their own threading should follow suit.
  bool deterministic = false;
};

} // namespace mosaic::ecs
