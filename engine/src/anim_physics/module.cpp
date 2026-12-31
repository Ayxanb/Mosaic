#include <mosaic/anim_physics/module.hpp>

#include <mosaic/anim_physics/ground.hpp>
#include <mosaic/anim_physics/ragdoll.hpp>
#include <mosaic/app/app.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/modules/module.hpp>
#include <mosaic/physics/scene.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include <memory>

namespace {

mosaic::VoidResult RegisterComponents(mosaic::serialize::TypeRegistry &types) {
  using namespace mosaic::serialize;
  constexpr u32 kSaved = kCompSnapshot | kCompReflectSerialize;
  MOSAIC_TRY(
      types.Register<mosaic::ecs::RagdollComponent>("ragdoll", "Ragdoll", "Physics", kSaved));
  return types.Register<mosaic::ecs::RagdollPartComponent>("ragdoll_part", "Ragdoll Part",
                                                           "Physics", kSaved);
}

mosaic::VoidResult DeactivateAnimPhysics(mosaic::App &app) {
  if (auto *types = app.Query<mosaic::serialize::TypeRegistry>())
    types->UnregisterModule(mosaic::CurrentModuleId());
  if (auto *rt = app.Query<mosaic::ecs::EcsRuntime>())
    rt->UnregisterModule(mosaic::CurrentModuleId());
  /* A query of the game stays. */
  const auto *scene = app.Query<mosaic::physics::Scene>();
  const auto *query = app.Query<mosaic::animation::GroundQuery>();
  if (scene && query && query->cast == mosaic::anim_physics::MakeGroundQuery(*scene).cast)
    app.RemoveResource<mosaic::animation::GroundQuery>();
  return {};
}

mosaic::VoidResult ActivateAnimPhysics(mosaic::App &app) {
  const auto *scene = app.Query<mosaic::physics::Scene>();
  if (!scene) {
    return std::unexpected(mosaic::Error{mosaic::ErrorCategory::InvalidArgument,
                                         "mosaic.anim_physics needs the scene of mosaic.physics"});
  }
  const auto activate = [&]() -> mosaic::VoidResult {
    if (auto *types = app.Query<mosaic::serialize::TypeRegistry>())
      MOSAIC_TRY(RegisterComponents(*types));
    if (!app.Query<mosaic::animation::GroundQuery>()) {
      MOSAIC_TRY(app.EmplaceResource<mosaic::animation::GroundQuery>(
          mosaic::anim_physics::MakeGroundQuery(*scene)));
    }
    if (auto *rt = app.Query<mosaic::ecs::EcsRuntime>())
      MOSAIC_TRY(rt->RegisterSystem(std::make_unique<mosaic::anim_physics::RagdollSystem>()));
    return {};
  };
  auto activated = activate();
  if (!activated)
    (void)DeactivateAnimPhysics(app); /* It cannot fail; the first error is the one to report. */
  return activated;
}

} /* namespace */

namespace mosaic::anim_physics {

[[nodiscard]] MOSAIC_ANIM_PHYSICS_API mosaic::ModuleDesc MakeAnimPhysicsModuleDesc() {
  return mosaic::ModuleDesc{
      .id = "mosaic.anim_physics",
      .version = mosaic::SemVer{1, 0, 0},
      .host_api = mosaic::HostApiRange(),
      .deps = {{.id = "mosaic.physics"}, {.id = "mosaic.animation"}},
      .conflicts = {},
      .load_order = 210,
      .activate = &ActivateAnimPhysics,
      .deactivate = &DeactivateAnimPhysics,
  };
}

} /* namespace mosaic::anim_physics */
