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

/* Entities are indices into the "entities" of the document. */
struct DocumentLinks {
  struct Parent {
    u32 child = 0u;
    u32 parent = 0u;
  };
  struct Relation {
    ecs::RelationId id = ecs::kInvalidRelationId;
    u32 source = 0u;
    u32 target = 0u;
  };
  struct Field {
    ecs::Entity owner{};
    const serialize::ComponentTypeDesc *type = nullptr;
    const serialize::ComponentFieldDesc *field = nullptr;
    u32 target = 0u;
  };
  std::vector<Parent> parents;
  std::vector<Relation> relations;
  std::vector<Field> fields;
};

/* Finds what a document links, by index or by the names in `names`. Reads the document and the
   registry only, so any thread can do it. */
[[nodiscard]] Result<DocumentLinks> ResolveLinks(const serialize::TypeRegistry &registry,
                                                 const nlohmann::json &entities_json,
                                                 const base::StringMap<size_t> &names,
                                                 std::span<const EntityReference> references);

/* Runs once every entity exists; `entities` are in the order of the document. On an error some
   links have been made. */
[[nodiscard]] VoidResult ApplyLinks(ecs::World &world, const DocumentLinks &links,
                                    std::span<const ecs::Entity> entities);

} /* namespace mosaic::scene */
