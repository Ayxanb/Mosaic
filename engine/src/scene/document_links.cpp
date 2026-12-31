#include "document_links.hpp"

#include <string>
#include <utility>
#include <vector>

#include <mosaic/ecs/relations.hpp>
#include <mosaic_internal/hierarchy_links.hpp>

namespace mosaic::scene {

using mosaic::detail::JsonAccess;
using mosaic::detail::kNoParent;

namespace {

/* The position in the document that `target` names. */
[[nodiscard]] Result<u32> Resolve(const nlohmann::json &target, const DocumentEntities &document,
                                  const std::string &what) {
  if (target.is_number_integer()) {
    /* A negative index becomes one that is out of range. */
    const u64 index = target.get<u64>();
    if (index < document.entities.size())
      return static_cast<u32>(index);
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 what + " index " + target.dump() + " is out of range"});
  }
  if (target.is_string()) {
    const auto it = document.names.find(target.get_ref<const std::string &>());
    if (it != document.names.end())
      return static_cast<u32>(it->second);
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, what + " names an unknown entity " + target.dump()});
  }
  return std::unexpected(Error{ErrorCategory::ParseFailure,
                               what + " must be null, an entity index, or an entity name"});
}

struct RelationEdge {
  ecs::RelationId relation;
  ecs::Entity source;
  ecs::Entity target;
};

[[nodiscard]] VoidResult ResolveRelations(const serialize::TypeRegistry &registry,
                                          const nlohmann::json &relations, size_t source,
                                          const DocumentEntities &document,
                                          const std::string &where,
                                          std::vector<RelationEdge> &out) {
  if (!relations.is_object())
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "Field 'relations'" + where + " must be an object"});
  for (const auto &[name, targets] : relations.items()) {
    const serialize::RelationTypeDesc *relation = registry.FindRelation(name);
    if (!relation || relation->relation_id == ecs::RelationIdFor<ecs::ChildOf>()) {
      return std::unexpected(
          Error{ErrorCategory::UnsupportedFormat, "Unknown scene relation '" + name + "'" + where});
    }
    if (!targets.is_array())
      return std::unexpected(Error{ErrorCategory::ParseFailure,
                                   "Relation '" + name + "'" + where + " must be an array"});
    for (const nlohmann::json &value : targets) {
      MOSAIC_TRY_ASSIGN(const u32 target,
                        Resolve(value, document, "Relation '" + name + "'" + where));
      out.push_back({relation->relation_id, document.entities[source], document.entities[target]});
    }
  }
  return {};
}

} /* anonymous namespace */

VoidResult LinkEntities(ecs::World &world, const serialize::TypeRegistry &registry,
                        const nlohmann::json &entities_json, const DocumentEntities &document,
                        std::span<const EntityReference> references) {
  /* Everything that can fail comes before the first link: a rollback of many linked entities costs
     far more than the links. */
  std::vector<u32> parents(entities_json.size(), kNoParent);
  std::vector<RelationEdge> relations;
  for (size_t i = 0u; i < entities_json.size(); ++i) {
    const nlohmann::json &entry = entities_json[i];
    const std::string where = " on entity " + std::to_string(i);
    if (const auto it = entry.find("parent"); it != entry.end() && !it->is_null()) {
      MOSAIC_TRY_ASSIGN(parents[i], Resolve(*it, document, "Parent" + where));
    }
    if (const auto it = entry.find("relations"); it != entry.end())
      MOSAIC_TRY(ResolveRelations(registry, *it, i, document, where, relations));
  }
  if (const u32 on_cycle = mosaic::detail::FindParentCycle(parents); on_cycle != kNoParent) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "Invalid parent hierarchy on entity " + std::to_string(on_cycle) +
                                     " (self-parent or cycle detected)"});
  }
  std::vector<ecs::Entity> targets;
  targets.reserve(references.size());
  for (const EntityReference &reference : references) {
    MOSAIC_TRY_ASSIGN(const u32 target, Resolve(JsonAccess::Raw(reference.target), document,
                                                "Field '" + reference.type->stable_name + "." +
                                                    reference.field->name + "'"));
    targets.push_back(document.entities[target]);
  }

  for (size_t i = 0u; i < parents.size(); ++i) {
    if (parents[i] != kNoParent)
      mosaic::detail::LinkParent(world, document.entities[i], document.entities[parents[i]]);
  }
  for (const RelationEdge &edge : relations)
    world.AddRelationById(edge.relation, edge.source, edge.target);

  /* Component storage may move until every component exists, so fields are set last. */
  for (size_t i = 0u; i < references.size(); ++i) {
    const EntityReference &reference = references[i];
    auto *component = static_cast<u8 *>(reference.type->get(world, reference.owner));
    if (component == nullptr) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "Component '" + reference.type->stable_name +
                                       "' was removed before entity reference link resolution"});
    }
    *reinterpret_cast<ecs::Entity *>(component + reference.field->offset) = targets[i];
  }
  return {};
}

} /* namespace mosaic::scene */
