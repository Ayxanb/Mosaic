#include <mosaic/animation/module.hpp>

#include <mosaic/animation/animation_system.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/animation/foot_placement.hpp>
#include <mosaic/animation/locomotion.hpp>
#include <mosaic/app/app.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/modules/module.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include <memory>
#include <vector>

namespace {

mosaic::VoidResult RegisterAnimationComponents(mosaic::serialize::TypeRegistry &types) {
  using namespace mosaic::serialize;
  MOSAIC_TRY(
      types.Register<mosaic::ecs::SkeletonComponent>("skeleton", "Skeleton", "Animation", 0u));

  MOSAIC_TRY(types.Register<mosaic::ecs::AnimatorComponent>("animator", "Animator", "Animation",
                                                            kCompSnapshot));
  MOSAIC_TRY(types.Register<mosaic::ecs::AnimationGraphComponent>(
      "animation_graph", "Animation Graph", "Animation", kCompSnapshot));
  MOSAIC_TRY(types.Register<mosaic::ecs::FootPlacementComponent>("foot_placement", "Foot Placement",
                                                                 "Animation", kCompSnapshot));
  return types.Register<mosaic::animation::LocomotionComponent>("locomotion", "Locomotion",
                                                                "Animation", 0u);
}

mosaic::VoidResult RegisterAnimationSystems(mosaic::ecs::EcsRuntime &rt) {
  MOSAIC_TRY(rt.RegisterSystem(std::make_unique<mosaic::animation::LocomotionSystem>()));
  MOSAIC_TRY(rt.RegisterSystem(std::make_unique<mosaic::animation::AnimatorSystem>()));
  return rt.RegisterSystem(std::make_unique<mosaic::animation::RootMotionSystem>());
}

mosaic::VoidResult DeactivateAnimation(mosaic::App &app) {
  if (auto *types = app.Query<mosaic::serialize::TypeRegistry>())
    types->UnregisterModule(mosaic::CurrentModuleId());
  if (auto *rt = app.Query<mosaic::ecs::EcsRuntime>())
    rt->UnregisterModule(mosaic::CurrentModuleId());
  return {};
}

mosaic::VoidResult ActivateAnimation(mosaic::App &app) {
  if (auto *types = app.Query<mosaic::serialize::TypeRegistry>()) {
    if (auto registered = RegisterAnimationComponents(*types); !registered) {
      types->UnregisterModule(mosaic::CurrentModuleId());
      return registered;
    }
  }
  if (auto *rt = app.Query<mosaic::ecs::EcsRuntime>()) {
    if (auto registered = RegisterAnimationSystems(*rt); !registered) {
      (void)DeactivateAnimation(app);
      return registered;
    }
  }
  return {};
}

} /* namespace */

namespace mosaic::animation {

[[nodiscard]] MOSAIC_ANIMATION_API mosaic::ModuleDesc MakeAnimationModuleDesc() {
  return mosaic::ModuleDesc{
      .id = "mosaic.animation",
      .version = {1, 0, 0},
      .host_api = mosaic::HostApiRange(),
      .deps = {},
      .conflicts = {},
      .load_order = 35,
      .activate = &ActivateAnimation,
      .deactivate = &DeactivateAnimation,
  };
}

} /* namespace mosaic::animation */
