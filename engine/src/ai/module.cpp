#include <mosaic/ai/module.hpp>

#include <mosaic/ai/behavior_tree_system.hpp>
#include <mosaic/ai/crowd_agent.hpp>
#include <mosaic/ai/navigation.hpp>
#include <mosaic/app/app.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/modules/module.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include <memory>

namespace {

constexpr u32 kDefaultRepathBudgetPerFrame = 32u;

mosaic::VoidResult RegisterAiComponents(mosaic::serialize::TypeRegistry &types) {
  using namespace mosaic::serialize;
  constexpr u32 kSaved = kCompSnapshot | kCompReflectSerialize;
  MOSAIC_TRY(
      types.Register<mosaic::ai::CrowdAgentComponent>("crowd_agent", "Crowd Agent", "AI", kSaved));
  MOSAIC_TRY(
      types.Register<mosaic::ai::PerceptionComponent>("perception", "Perception", "AI", kSaved));
  MOSAIC_TRY(
      types.Register<mosaic::ai::NavMeshAgentComponent>("nav_agent", "Nav Agent", "AI", kSaved));
  return types.Register<mosaic::ai::PerceptionTargetComponent>("perception_target",
                                                               "Perception Target", "AI", kSaved);
}

mosaic::VoidResult RegisterAiSystems(mosaic::ecs::EcsRuntime &rt) {
  auto nav_sys = std::make_unique<mosaic::ai::NavigationSystem>();
  nav_sys->max_repaths_per_frame = kDefaultRepathBudgetPerFrame;
  MOSAIC_TRY(rt.RegisterSystem(std::move(nav_sys)));
  MOSAIC_TRY(rt.RegisterSystem(std::make_unique<mosaic::ai::PerceptionSystem>()));
  MOSAIC_TRY(rt.RegisterSystem(std::make_unique<mosaic::ai::BehaviorTreeSystem>()));
  return rt.RegisterSystem(std::make_unique<mosaic::ai::CrowdAvoidanceSystem>());
}

mosaic::VoidResult DeactivateAi(mosaic::App &app) {
  if (auto *types = app.Query<mosaic::serialize::TypeRegistry>())
    types->UnregisterModule(mosaic::CurrentModuleId());
  if (auto *rt = app.Query<mosaic::ecs::EcsRuntime>())
    rt->UnregisterModule(mosaic::CurrentModuleId());
  return {};
}

mosaic::VoidResult ActivateAi(mosaic::App &app) {
  if (auto *types = app.Query<mosaic::serialize::TypeRegistry>()) {
    if (auto registered = RegisterAiComponents(*types); !registered) {
      types->UnregisterModule(mosaic::CurrentModuleId());
      return registered;
    }
  }
  if (auto *rt = app.Query<mosaic::ecs::EcsRuntime>()) {
    if (auto registered = RegisterAiSystems(*rt); !registered) {
      (void)DeactivateAi(app);
      return registered;
    }
  }
  return {};
}

} /* namespace */

namespace mosaic::ai {

[[nodiscard]] MOSAIC_AI_API mosaic::ModuleDesc MakeAiModuleDesc() {
  return mosaic::ModuleDesc{
      .id = "mosaic.ai",
      .version = {1, 0, 0},
      .host_api = mosaic::HostApiRange(),
      .deps = {},
      .conflicts = {},
      .load_order = 40,
      .activate = &ActivateAi,
      .deactivate = &DeactivateAi,
  };
}

} /* namespace mosaic::ai */
