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
  const auto tick = [&](ecs::Entity entity, BehaviorTreeComponent &bt) {
    if (!bt.tree)
      return;
    BtContext bt_ctx;
    bt_ctx.world = &world;
    bt_ctx.entity = entity;
    bt_ctx.blackboard = &bt.blackboard;
    bt_ctx.dt = ctx.dt;
    bt_ctx.commands = &ctx.commands;
    bt.tree->Tick(bt_ctx);
  };
  if (parallel) {
    world.View<BehaviorTreeComponent>().ForEachParallel(tick);
    return;
  }
  for (auto [entity, bt] : world.View<BehaviorTreeComponent>())
    tick(entity, bt);
}

} /* namespace mosaic::ai */
