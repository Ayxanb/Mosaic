#include <mosaic/serialize/hot_reload_binding.hpp>

#include <algorithm>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/ecs/registry_freeze.hpp>
#include <mosaic/modules/hot_reload.hpp>
#include <mosaic/platform/shared_library.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "serialize_log.hpp"

namespace mosaic::serialize {

namespace {

struct SavedComponent {
  std::string name;
  /* Field values; empty for tags and for types without reflected fields. */
  std::vector<u8> blob;
  std::vector<ecs::Entity> owners;
};

struct Binding {
  ecs::EcsRuntime *runtime = nullptr;
  serialize::TypeRegistry *types = nullptr;
  ModuleId module_id = kEngineModuleId;
  std::optional<ecs::RegistryQuiescenceScope> window;
  /* Taken from the outgoing library and kept until the operation ends, so a
     rollback restores the same values. */
  std::optional<std::vector<SavedComponent>> saved;

  [[nodiscard]] VoidResult Check(void *image) const {
    const ecs::World &world = runtime->GetWorld();
    if (world.IsIteratingQueries()) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "Cannot reload a module while a query is iterating"});
    }
    for (const ecs::detail::StorageOwner &owner : ecs::detail::WorldAccess::StorageOwners(world)) {
      if (owner.count != 0u && platform::AddressInLibrary(image, owner.code) &&
          !types->FindById(owner.id)) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument,
                  std::format("Cannot reload: {} instances of component id {} are managed by the "
                              "module's code and the type is not registered in the TypeRegistry",
                              owner.count, owner.id)});
      }
    }
    return {};
  }

  void Save() {
    ecs::World &world = runtime->GetWorld();
    saved.emplace();
    for (const auto &type : types->Types()) {
      if (type->owner_module != module_id || !type->entities)
        continue;
      SavedComponent component{
          .name = type->stable_name, .blob = {}, .owners = type->entities(world)};
      if (component.owners.empty())
        continue;
      serialize::SaveComponentsToBlob(world, *type, component.blob);
      saved->push_back(std::move(component));
    }
  }

  /* Leaves nothing behind that points into `image`. */
  void Detach(void *image) {
    ecs::World &world = runtime->GetWorld();
    runtime->Commands().Flush(world);
    if (!saved)
      Save();
    for (const auto &type : types->Types())
      if (type->owner_module == module_id)
        world.ResetComponent(type->type_id);
    for (const ecs::detail::StorageOwner &owner : ecs::detail::WorldAccess::StorageOwners(world)) {
      if (!platform::AddressInLibrary(image, owner.code))
        continue;
      const serialize::ComponentTypeDesc *type = types->FindById(owner.id);
      if (type && type->batch_default) {
        ecs::detail::WorldAccess::Rebind(world, type->batch_default());
        continue;
      }
      if (owner.count != 0u) {
        MOSAIC_LOG_WARN(logcat::LogSerialize,
                        "Dropping {} instances of unregistered component id {} with the module",
                        owner.count, owner.id);
      }
      world.ResetComponent(owner.id);
    }
    ecs::detail::WorldAccess::RemoveHooksIf(
        world,
        [](const void *code, void *library) { return platform::AddressInLibrary(library, code); },
        image);
    runtime->UnregisterModule(module_id);
    types->UnregisterModule(module_id);
  }

  [[nodiscard]] VoidResult Restore() {
    ecs::World &world = runtime->GetWorld();
    if (saved) {
      for (const SavedComponent &component : *saved) {
        const serialize::ComponentTypeDesc *type = types->Find(component.name);
        if (!type || !type->add) {
          MOSAIC_LOG_WARN(logcat::LogSerialize,
                          "Component '{}' is gone from the reloaded module; {} instances dropped",
                          component.name, component.owners.size());
          continue;
        }
        if (!component.blob.empty()) {
          /* on_load may have destroyed some owners; those are not restored. */
          const auto alive = std::ranges::count_if(
              component.owners, [&](ecs::Entity entity) { return world.IsValid(entity); });
          if (serialize::LoadComponentsFromBlob(world, *type, component.blob) !=
              static_cast<u32>(alive)) {
            return std::unexpected(
                Error{ErrorCategory::ParseFailure,
                      std::format("Could not restore component '{}'", component.name)});
          }
          continue;
        }
        if (!type->is_tag) {
          MOSAIC_LOG_WARN(logcat::LogSerialize,
                          "Component '{}' has no reflected fields; restored with default values",
                          component.name);
        }
        for (const ecs::Entity entity : component.owners)
          if (world.IsValid(entity))
            (void)type->add(world, entity);
      }
    }
    return runtime->Rebuild();
  }
};

} /* namespace */

VoidResult BindEcsHotReload(ShadowCopyModuleLoader &loader, ecs::EcsRuntime &runtime,
                            serialize::TypeRegistry &types, ModuleId module_id) {
  if (IsPermanentModule(module_id)) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "The engine module cannot be hot-reloaded"});
  }
  if (loader.IsLoaded()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "Bind ECS hot reload before the first module load"});
  }
  auto binding = std::make_shared<Binding>();
  binding->runtime = &runtime;
  binding->types = &types;
  binding->module_id = module_id;

  loader.SetHooks(ReloadHooks{
      .module_id = module_id,
      .begin = [binding](App &) { binding->window.emplace(); },
      .check_unload = [binding](App &, void *image) { return binding->Check(image); },
      .before_unload = [binding](App &, void *image) { binding->Detach(image); },
      .after_reload = [binding](App &) { return binding->Restore(); },
      .end =
          [binding](App &) {
            binding->saved.reset();
            binding->window.reset();
          },
  });
  return {};
}

} /* namespace mosaic::serialize */
