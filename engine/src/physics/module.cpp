#include <mosaic/physics/module.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/modules/module.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/interpolation.hpp>
#include <mosaic/physics/physics_system.hpp>
#include <mosaic/physics/scene.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include <memory>

namespace {

/* Schema 1 stored two angles in degrees under `*_deg` names. */
mosaic::VoidResult MigrateColliderDegrees(mosaic::JsonValue &component) {
  const std::optional<mosaic::JsonView> degrees = component.Find("rotation_euler_deg");
  if (!degrees)
    return {};
  if (!degrees->IsArray() || degrees->Size() != 3u) {
    return std::unexpected(mosaic::Error{mosaic::ErrorCategory::ParseFailure,
                                         "collider rotation_euler_deg must be an array of 3"});
  }
  mosaic::JsonValue radians = mosaic::JsonValue::Array();
  for (u64 i = 0u; i < 3u; ++i) {
    const mosaic::Result<f64> value = degrees->At(i).AsF64();
    MOSAIC_TRY(value);
    MOSAIC_TRY(radians.Push(mosaic::JsonValue(glm::radians(*value))));
  }
  component.Erase("rotation_euler_deg");
  return component.Set("rotation_euler", std::move(radians));
}

mosaic::VoidResult MigrateCharacterDegrees(mosaic::JsonValue &component) {
  const std::optional<mosaic::JsonView> degrees = component.Find("max_slope_deg");
  if (!degrees)
    return {};
  const mosaic::Result<f64> value = degrees->AsF64();
  MOSAIC_TRY(value);
  component.Erase("max_slope_deg");
  return component.Set("max_slope", mosaic::JsonValue(glm::radians(*value)));
}

template <typename T>
mosaic::VoidResult RegisterVersioned(mosaic::serialize::TypeRegistry &types, std::string_view name,
                                     std::string_view display_name, u32 flags,
                                     mosaic::serialize::ComponentMigratorFn from_v1) {
  auto desc = mosaic::serialize::DescribeComponent<T>(name, display_name, "Physics", flags);
  desc.schema_version = 2u;
  MOSAIC_TRY(types.Register(std::move(desc)));
  return types.RegisterMigrator(name, 1u, 2u, std::move(from_v1));
}

mosaic::VoidResult RegisterPhysicsComponents(mosaic::serialize::TypeRegistry &types) {
  using namespace mosaic::serialize;
  constexpr u32 kSaved = kCompSnapshot | kCompReflectSerialize;
  MOSAIC_TRY(RegisterVersioned<mosaic::ecs::ColliderComponent>(types, "collider", "Collider",
                                                               kSaved, &MigrateColliderDegrees));
  MOSAIC_TRY(
      types.Register<mosaic::ecs::RigidbodyComponent>("rigidbody", "Rigidbody", "Physics", kSaved));
  MOSAIC_TRY(types.Register<mosaic::ecs::JointComponent>("joint", "Joint", "Physics", kSaved));
  MOSAIC_TRY(RegisterVersioned<mosaic::ecs::CharacterControllerComponent>(
      types, "character_controller", "Character Controller", kSaved, &MigrateCharacterDegrees));
  return types.Register<mosaic::ecs::MeshColliderComponent>("mesh_collider", "Mesh Collider",
                                                            "Physics");
}

mosaic::VoidResult DeactivatePhysics(mosaic::App &app) {
  if (auto *types = app.Query<mosaic::serialize::TypeRegistry>())
    types->UnregisterModule(mosaic::CurrentModuleId());
  if (auto *rt = app.Query<mosaic::ecs::EcsRuntime>())
    rt->UnregisterModule(mosaic::CurrentModuleId());
  app.RemoveResource<mosaic::physics::Scene>();
  return {};
}

mosaic::VoidResult RegisterPhysicsSystems(mosaic::ecs::EcsRuntime &rt) {
  MOSAIC_TRY(rt.RegisterSystem(std::make_unique<mosaic::physics::PhysicsSystem>()));
  return rt.RegisterSystem(std::make_unique<mosaic::physics::TransformInterpolationSystem>());
}

mosaic::VoidResult ActivatePhysics(mosaic::App &app) {
  if (auto *types = app.Query<mosaic::serialize::TypeRegistry>()) {
    if (auto registered = RegisterPhysicsComponents(*types); !registered) {
      types->UnregisterModule(mosaic::CurrentModuleId());
      return registered;
    }
  }
  const auto *config = app.Query<mosaic::physics::PhysicsConfig>();
  mosaic::Result<mosaic::physics::Scene *> scene = app.EmplaceResource<mosaic::physics::Scene>();
  if (!scene) {
    /* The app already has a scene that this module does not own. */
    if (auto *types = app.Query<mosaic::serialize::TypeRegistry>())
      types->UnregisterModule(mosaic::CurrentModuleId());
    return std::unexpected(std::move(scene.error()));
  }
  if (auto initialized = (*scene)->Initialize(config ? *config : mosaic::physics::PhysicsConfig{});
      !initialized) {
    /* DeactivatePhysics cannot fail; the initialization error is the one to report. */
    (void)DeactivatePhysics(app);
    return std::unexpected(std::move(initialized).error().WithContext("Physics initialization"));
  }

  if (auto *rt = app.Query<mosaic::ecs::EcsRuntime>()) {
    if (auto registered = RegisterPhysicsSystems(*rt); !registered) {
      /* As above. */
      (void)DeactivatePhysics(app);
      return registered;
    }
  }
  return {};
}

} /* namespace */

namespace mosaic::physics {

[[nodiscard]] MOSAIC_PHYSICS_API mosaic::ModuleDesc MakePhysicsModuleDesc() {
  return mosaic::ModuleDesc{
      .id = "mosaic.physics",
      .version = mosaic::SemVer{1, 0, 0},
      .host_api = mosaic::HostApiRange(),
      .deps = {},
      .conflicts = {},
      .load_order = 200,
      .activate = &ActivatePhysics,
      .deactivate = &DeactivatePhysics,
  };
}

} /* namespace mosaic::physics */
