#pragma once

#include <string_view>
#include <vector>

#include <mosaic/ecs/component_id.hpp>
#include <mosaic/ecs/ecs.hpp>
#include <mosaic/ecs/resource_id.hpp>
#include <mosaic/ecs/system_context.hpp>

namespace mosaic::ecs {

/// Component ids of Ts, for SystemDescription access lists.
template <typename... Ts> [[nodiscard]] inline std::vector<ComponentId> ComponentIds() {
  return {ComponentIdFor<Ts>()...};
}

/// Resource ids of Ts, for SystemDescription access lists.
template <typename... Ts> [[nodiscard]] inline std::vector<ResourceId> ResourceIds() {
  return {ResourceIdFor<Ts>()...};
}

/// Scheduling declaration of a system, read once at registration. The scheduler trusts the access
/// lists: an access that is not declared can race.
struct SystemDescription {
  /// Unique within a scheduler. The viewed characters must outlive the registration.
  std::string_view name;
  SystemPhase phase = SystemPhase::Update;
  SystemDomain domain = SystemDomain::Simulation;
  std::vector<ComponentId> reads;
  std::vector<ComponentId> writes;
  /// Resource accesses, hazard-checked like component accesses. The two id spaces never
  /// cross-match.
  std::vector<ResourceId> read_resources;
  std::vector<ResourceId> write_resources;
  /// Ordered against every other system of its stage, so it never overlaps one.
  bool exclusive = false;
  /// Systems of the same stage that must run after (`before`) or before (`after`) this one, as hard
  /// edges on top of the data graph. Use only for order the data graph cannot express; an unknown
  /// name fails Build().
  std::vector<std::string_view> before;
  std::vector<std::string_view> after;
  /// Pins execution to the thread calling SystemScheduler::Run().
  bool main_thread_only = false;
};

/// A unit of work run once per stage execution.
struct System {
  virtual ~System() = default;
  [[nodiscard]] virtual SystemDescription Describe() const = 0;
  /// May run on a worker thread, concurrently with systems whose declared accesses do not conflict.
  /// Structural changes go through context.commands.
  virtual void Execute(SystemContext &context) = 0;
};

} // namespace mosaic::ecs
