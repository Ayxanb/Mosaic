#include "document_links.hpp"

#include <string>
#include <utility>

#include <mosaic/ecs/relations.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>

namespace mosaic::scene {

using mosaic::detail::JsonAccess;

namespace {

[[nodiscard]] Result<u32> Resolve(const nlohmann::json &target, size_t entity_count,
                                  const base::StringMap<size_t> &names, const std::string &what) {
  if (target.is_number_integer()) {
    /* A negative index becomes one that is out of range. */
    const u64 index = target.get<u64>();
    if (index < entity_count)
      return static_cast<u32>(index);
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 what + " index " + target.dump() + " is out of range"});
  }
  if (target.is_string()) {
    const auto it = names.find(target.get_ref<const std::string &>());
    if (it != names.end())
      return static_cast<u32>(it->second);
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, what + " names an unknown entity " + target.dump()});
  }
  return std::unexpected(Error{ErrorCategory::ParseFailure,
                               what + " must be null, an entity index, or an entity name"});
}

[[nodiscard]] std::string OnEntity(size_t index) { return " on entity " + std::to_string(index); }

} /* anonymous namespace */

Result<DocumentLinks> ResolveLinks(const serialize::TypeRegistry &registry,
                                   const nlohmann::json &entities_json,
                                   const base::StringMap<size_t> &names,
                                   std::span<const EntityReference> references) {
  const size_t count = entities_json.size();
  DocumentLinks links;
  for (size_t i = 0u; i < count; ++i) {
    const nlohmann::json &entry = entities_json[i];
    const u32 source = static_cast<u32>(i);
    if (const auto it = entry.find("parent"); it != entry.end() && !it->is_null()) {
      MOSAIC_TRY_ASSIGN(const u32 parent, Resolve(*it, count, names, "Parent" + OnEntity(i)));
      links.parents.push_back({.child = source, .parent = parent});
    }
    const auto relations = entry.find("relations");
    if (relations == entry.end())
      continue;
    if (!relations->is_object())
      return std::unexpected(Error{ErrorCategory::ParseFailure,
                                   "Field 'relations'" + OnEntity(i) + " must be an object"});
    for (const auto &[name, targets] : relations->items()) {
      const std::string what = "Relation '" + name + "'" + OnEntity(i);
      const serialize::RelationTypeDesc *relation = registry.FindRelation(name);
      if (!relation || relation->relation_id == ecs::RelationIdFor<ecs::ChildOf>()) {
        return std::unexpected(Error{ErrorCategory::UnsupportedFormat,
                                     "Unknown scene relation '" + name + "'" + OnEntity(i)});
      }
      if (!targets.is_array())
        return std::unexpected(Error{ErrorCategory::ParseFailure, what + " must be an array"});
      for (const nlohmann::json &value : targets) {
        MOSAIC_TRY_ASSIGN(const u32 target, Resolve(value, count, names, what));
        links.relations.push_back(
            {.id = relation->relation_id, .source = source, .target = target});
      }
    }
  }
  for (const EntityReference &reference : references) {
    MOSAIC_TRY_ASSIGN(const u32 target, Resolve(JsonAccess::Raw(reference.target), count, names,
                                                "Field '" + reference.type->stable_name + "." +
                                                    reference.field->name + "'"));
    links.fields.push_back({.owner = reference.owner,
                            .type = reference.type,
                            .field = reference.field,
                            .target = target});
  }
  return links;
}

VoidResult ApplyLinks(ecs::World &world, const DocumentLinks &links,
                      std::span<const ecs::Entity> entities) {
  for (const DocumentLinks::Parent &link : links.parents) {
    if (!world::TrySetParent(world, entities[link.child], entities[link.parent])) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "Invalid parent hierarchy" + OnEntity(link.child) +
                                                    " (self-parent or cycle detected)"});
    }
  }
  for (const DocumentLinks::Relation &link : links.relations)
    world.AddRelationById(link.id, entities[link.source], entities[link.target]);

  /* Component storage may move until every component exists, so fields are set last. */
  for (const DocumentLinks::Field &link : links.fields) {
    auto *component = static_cast<u8 *>(link.type->get(world, link.owner));
    if (component == nullptr) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "Component '" + link.type->stable_name +
                                       "' was removed before entity reference link resolution"});
    }
    *reinterpret_cast<ecs::Entity *>(component + link.field->offset) = entities[link.target];
  }
  return {};
}

} /* namespace mosaic::scene */
