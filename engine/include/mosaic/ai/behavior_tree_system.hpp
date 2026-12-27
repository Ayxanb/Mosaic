#pragma once

#include <string_view>
#include <vector>

#include <mosaic/ai/behavior_tree.hpp>
#include <mosaic/ecs/system_scheduler.hpp>

namespace mosaic::ai {

/// Ticks every BehaviorTreeComponent in the Update phase. Exclusive by default, so leaves may touch
/// anything on ctx.world. With `parallel` set it ticks agents concurrently under the declared
/// access sets: leaves must use only those, thread-safe resources, and bt_ctx.commands for
/// structural changes.
struct MOSAIC_AI_API BehaviorTreeSystem final : ecs::System {
  bool parallel = false;
  std::vector<ecs::ComponentId> extra_reads;
  std::vector<ecs::ComponentId> extra_writes;
  std::vector<ecs::ResourceId> read_resources;
  std::vector<ecs::ResourceId> write_resources;

  [[nodiscard]] ecs::SystemDescription Describe() const override;
  void Execute(ecs::SystemContext &ctx) override;
};

} // namespace mosaic::ai
