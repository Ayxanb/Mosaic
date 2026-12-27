#pragma once

/* Links between the entities of a scene or prefab document: parents, relations and entity fields.
 */
#include <span>
#include <vector>

#include <mosaic/base/hash.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include <mosaic_internal/json_access.hpp>

namespace mosaic::scene {

using EntityReference = serialize::TypeRegistry::EntityReference;

struct DocumentEntities {
  std::span<const ecs::Entity> entities; /* in the order of the document's "entities" */
  const base::StringMap<size_t> &names;
};

/* Runs once every entity exists. On an error some links have been made. */
[[nodiscard]] VoidResult LinkEntities(ecs::World &world, const serialize::TypeRegistry &registry,
                                      const nlohmann::json &entities_json,
                                      const DocumentEntities &document,
                                      std::span<const EntityReference> references);

} /* namespace mosaic::scene */
