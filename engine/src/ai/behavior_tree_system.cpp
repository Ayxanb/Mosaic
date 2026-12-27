#include <mosaic/ai/behavior_tree_system.hpp>

namespace mosaic::ai {

ecs::SystemDescription BehaviorTreeSystem::Describe() const {
  std::vector<ecs::ComponentId> writes = {ecs::ComponentIdFor<BehaviorTreeComponent>()};
  writes.insert(writes.end(), extra_writes.begin(), extra_writes.end());
  return ecs::SystemDescription{
      .name = "mosaic.ai.behavior_tree",
      .phase = ecs::SystemPhase::Update,
      .reads = extra_reads,
      .writes = std::move(writes),
      .read_resources = read_resources,
      .write_resources = write_resources,
      .exclusive = !parallel,
      .after = {"mosaic.ai.perception"},
  };
}

void BehaviorTreeSystem::Execute(ecs::SystemContext &ctx) {
  auto &world = *ctx.world;
  if (parallel) {
    world.View<BehaviorTreeComponent>().ForEachParallel(
        [&](ecs::Entity e, BehaviorTreeComponent &bt) {
          if (!bt.tree)
            return;
          BtContext bt_ctx;
          bt_ctx.world = &world;
          bt_ctx.entity = e;
          bt_ctx.blackboard = &bt.blackboard;
          bt_ctx.dt = ctx.dt;
          bt_ctx.commands = &ctx.commands;
          bt.tree->Tick(bt_ctx);
        });
    return;
  }

  for (auto [e, bt] : world.View<BehaviorTreeComponent>()) {
    if (!bt.tree)
      continue;
    BtContext bt_ctx;
    bt_ctx.world = &world;
    bt_ctx.entity = e;
    bt_ctx.blackboard = &bt.blackboard;
    bt_ctx.dt = ctx.dt;
    bt_ctx.commands = &ctx.commands;
    bt.tree->Tick(bt_ctx);
  }
}

} /* namespace mosaic::ai */
