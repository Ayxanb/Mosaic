#pragma once

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/core/module_id.hpp>

namespace mosaic {
class ShadowCopyModuleLoader;
namespace ecs {
class EcsRuntime;
}
namespace serialize {
class TypeRegistry;
}
} // namespace mosaic

namespace mosaic::serialize {

/// Installs the loader hooks that move ECS state across a hot reload of the module running as
/// `module_id` (from App::AllocateModuleId()).
///
/// The module's on_load registers its systems (EcsRuntime::RegisterSystem), resources
/// (Resources().Add<T>(CurrentModuleId(), ...)) and component types (TypeRegistry::Register).
/// Before the old library goes, the components of types it registered are saved by field name and
/// removed, its registrations are dropped, and storage of other components that its code manages is
/// moved to the owner's code. After the new on_load, saved values are restored onto the same
/// entities and the scheduler is rebuilt. Entities and components owned by others are not touched.
///
/// A reload is refused while a query is iterating, and when the library manages live components of
/// a type that is not registered in `types`. Every swap runs inside an
/// ecs::RegistryQuiescenceScope. Call Load/Unload between steps, from the thread that steps the
/// App. `loader`, `runtime` and `types` must stay alive until the loader has unloaded. Fails for
/// the engine module id and for a loader that already has a module.
[[nodiscard]] MOSAIC_SERIALIZE_API VoidResult BindEcsHotReload(ShadowCopyModuleLoader &loader,
                                                               ecs::EcsRuntime &runtime,
                                                               serialize::TypeRegistry &types,
                                                               ModuleId module_id);

} // namespace mosaic::serialize
