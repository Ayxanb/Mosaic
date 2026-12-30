#pragma once

// Reflection-driven binary world save/load (MOSW).
// Stores every alive entity in dense slots 0..N-1 with its registered reflected
// and tag components and entity relations. Loading validates the header,
// checksum and bounds, migrates older component schemas, remaps entity
// references, and rejects torn or cyclic hierarchies.

#include <span>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/ecs/relations.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/serialize/type_registry.hpp>

namespace mosaic::serialize {

/// Counts from LoadWorldFromBlob(); "skipped" types are those the registry does not know.
struct WorldLoadSummary {
  u32 entity_count = 0u;
  u32 component_types_loaded = 0u;
  u32 component_records_loaded = 0u;
  u32 component_types_skipped = 0u;
  u32 migrations_applied = 0u;
  u32 relation_types_loaded = 0u;
  u32 relation_edges_loaded = 0u;
  u32 relation_types_skipped = 0u;
};

/// Serializes all alive entities, their registered reflected and tag components and registered
/// relations into a self-contained checksummed blob, replacing `out_blob`. Types without reflected
/// fields that are not tags are omitted.
///
/// The bytes depend only on what is saved and on the order of the entity indices: saving a world
/// twice gives identical bytes, and so does saving an empty or Clear()ed world after loading the
/// blob into it. To that end ecs::ChildOf edges and HierarchyComponent links are saved in
/// agreement, and a TransformComponent with a WorldTransformComponent, as a load leaves them.
/// Strings end at their first null character.
MOSAIC_SERIALIZE_API void SaveWorldToBlob(const ecs::World &world, const TypeRegistry &registry,
                                          std::vector<u8> &out_blob);

/// Validates and loads a world blob into `world` as fresh entities, adding to what is there,
/// migrating older component schemas and remapping entity references and relations. Entities are
/// created with new handles, their index order matching the order they were saved in.
/// HierarchyComponent links and ecs::ChildOf edges are restored in agreement: either implies the
/// other. A world without entities takes over the ecs::World::Origin() of the saved one; in any
/// other, the loaded transforms are converted to the origin it has.
///
/// Fails with InvalidArgument for a truncated, corrupt or inconsistent blob and UnsupportedFormat
/// for a newer format or schema version. Entities created by a failed load are destroyed.
[[nodiscard]] MOSAIC_SERIALIZE_API Result<WorldLoadSummary>
LoadWorldFromBlob(ecs::World &world, const TypeRegistry &registry, std::span<const u8> blob);

} // namespace mosaic::serialize
