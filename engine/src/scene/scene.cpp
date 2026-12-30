#include "mosaic/scene/scene.hpp"

#include <mosaic_internal/bounded_json.hpp>

#include <algorithm>
#include <memory>
#include <utility>

#include <mosaic/ecs/relations.hpp>

#include "document_links.hpp"
#include "scene_contents.hpp"
#include "scene_log.hpp"

namespace mosaic::scene {

using mosaic::detail::JsonAccess;

namespace {

constexpr u32 kSceneDocumentVersion = 1u;

[[nodiscard]] u64 EntityKey(mosaic::ecs::Entity e) noexcept {
  return (static_cast<u64>(e.index) << 32u) | static_cast<u64>(e.version);
}

void RollbackCreatedEntities(mosaic::ecs::World &world, std::span<const mosaic::ecs::Entity> list) {
  for (auto it = list.rbegin(); it != list.rend(); ++it) {
    if (world.IsValid(*it)) {
      mosaic::world::DestroyEntity(world, *it);
    }
  }
}

} /* anonymous namespace */

Result<SceneContents> ReadSceneContents(mosaic::ecs::World &world, const nlohmann::json &scene_json,
                                        const TypeRegistry &registry) {
  if (!scene_json.is_object()) {
    return std::unexpected(Error{ErrorCategory::ParseFailure, "Scene JSON root must be an object"});
  }

  if (const auto it = scene_json.find("schema_version");
      it != scene_json.end() && *it != kSceneDocumentVersion) {
    return std::unexpected(
        Error{ErrorCategory::UnsupportedFormat, "Unsupported scene schema_version " + it->dump()});
  }

  SceneContents contents{};
  SceneLoadResult &result = contents.scene;

  /* Decode optional pack version metadata. */
  if (scene_json.contains("packs")) {
    const auto &packs_json = scene_json.at("packs");
    if (!packs_json.is_array()) {
      return std::unexpected(
          Error{ErrorCategory::ParseFailure, "Scene field 'packs' must be an array"});
    }
    result.source_packs.reserve(packs_json.size());
    for (size_t i = 0u; i < packs_json.size(); ++i) {
      const auto &entry = packs_json[i];
      if (!entry.is_object() || !entry.contains("id") || !entry.at("id").is_string() ||
          !entry.contains("version") || !entry.at("version").is_string()) {
        return std::unexpected(
            Error{ErrorCategory::ParseFailure,
                  "Scene pack entry " + std::to_string(i) +
                      " must be an object with string 'id' and 'version' fields"});
      }
      result.source_packs.push_back(PackVersionRecord{
          .id = entry.at("id").get<std::string>(),
          .version = entry.at("version").get<std::string>(),
      });
    }
  }

  if (!scene_json.contains("entities")) {
    return contents;
  }

  const auto &entities_json = scene_json.at("entities");
  if (!entities_json.is_array()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "Scene field 'entities' must be an array"});
  }

  result.entities.reserve(entities_json.size());
  mosaic::base::StringMap<size_t> name_to_index;
  name_to_index.reserve(entities_json.size());
  std::vector<EntityReference> references;

  /* Create entities and deserialize (and migrate if needed) all components. */
  for (size_t i = 0u; i < entities_json.size(); ++i) {
    const auto &ent_json = entities_json[i];
    if (!ent_json.is_object()) {
      RollbackCreatedEntities(world, result.entities);
      return std::unexpected(
          Error{ErrorCategory::ParseFailure,
                "Scene entity entry " + std::to_string(i) + " must be a JSON object"});
    }

    const mosaic::ecs::Entity entity = world.Create();
    result.entities.push_back(entity);

    if (ent_json.contains("name") && ent_json.at("name").is_string()) {
      const std::string ent_name = ent_json.at("name").get<std::string>();
      if (!ent_name.empty()) {
        name_to_index.try_emplace(ent_name, i);
      }
    }

    if (ent_json.contains("components")) {
      const auto &comps_json = ent_json.at("components");
      if (!comps_json.is_object()) {
        RollbackCreatedEntities(world, result.entities);
        return std::unexpected(
            Error{ErrorCategory::ParseFailure, "Scene entity " + std::to_string(i) +
                                                   " field 'components' must be a JSON object"});
      }

      for (const auto &[comp_name, comp_entry] : comps_json.items()) {
        Result<u32> migrated = registry.ReadComponent(
            world, entity, comp_name, JsonAccess::ViewOf(comp_entry), {}, &references);
        if (!migrated) {
          RollbackCreatedEntities(world, result.entities);
          return std::unexpected(std::move(migrated.error()));
        }
        result.migrations_applied += *migrated;
      }
    }

    if (const auto *nc = world.TryGet<mosaic::ecs::NameComponent>(entity)) {
      const std::string_view sv = nc->Get();
      if (!sv.empty()) {
        name_to_index.try_emplace(std::string(sv), i);
      }
    }
  }

  Result<DocumentLinks> links = ResolveLinks(registry, entities_json, name_to_index, references);
  if (!links) {
    RollbackCreatedEntities(world, result.entities);
    return std::unexpected(std::move(links.error()));
  }
  contents.links = std::move(*links);
  return contents;
}

Result<SceneLoadResult> InstantiateScene(mosaic::ecs::World &world, JsonView scene_view,
                                         const TypeRegistry &registry) {
  MOSAIC_TRY_ASSIGN(SceneContents contents,
                    ReadSceneContents(world, JsonAccess::Raw(scene_view), registry));
  SceneLoadResult &result = contents.scene;
  /* Now that all of the entities exist. */
  if (VoidResult linked = ApplyLinks(world, contents.links, result.entities); !linked) {
    RollbackCreatedEntities(world, result.entities);
    return std::unexpected(std::move(linked.error()));
  }

  MOSAIC_LOG_DEBUG(logcat::LogScene, "Instantiated scene: {} entities, {} migrations applied",
                   result.entities.size(), result.migrations_applied);
  return std::move(result);
}

Result<SceneLoadResult> InstantiateSceneFromJsonText(mosaic::ecs::World &world,
                                                     std::string_view json_text,
                                                     const TypeRegistry &registry) {
  const nlohmann::json parsed = detail::ParseBoundedJson(json_text);
  if (parsed.is_discarded()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "Malformed or oversized scene JSON"});
  }
  return InstantiateScene(world, JsonAccess::ViewOf(parsed), registry);
}

Result<JsonValue> SerializeScene(const mosaic::ecs::World &world,
                                 std::span<const mosaic::ecs::Entity> entities,
                                 const TypeRegistry &registry,
                                 std::span<const PackVersionRecord> active_packs) {
  std::unordered_map<u64, size_t> entity_to_index;
  entity_to_index.reserve(entities.size());
  for (size_t i = 0u; i < entities.size(); ++i) {
    if (!world.IsValid(entities[i])) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument,
                "Cannot serialize invalid entity at index " + std::to_string(i)});
    }
    entity_to_index.emplace(EntityKey(entities[i]), i);
  }
  size_t outside_references = 0u;
  /* Index of `target` in the document, or null. */
  const auto index_of = [&](mosaic::ecs::Entity target) -> nlohmann::json {
    if (!world.IsValid(target))
      return nullptr;
    const auto it = entity_to_index.find(EntityKey(target));
    if (it != entity_to_index.end())
      return it->second;
    ++outside_references;
    return nullptr;
  };

  nlohmann::json packs_json = nlohmann::json::array();
  for (const PackVersionRecord &pack : active_packs) {
    packs_json.push_back(nlohmann::json{
        {"id", pack.id},
        {"version", pack.version},
    });
  }

  nlohmann::json entities_json = nlohmann::json::array();
  for (size_t i = 0u; i < entities.size(); ++i) {
    const mosaic::ecs::Entity entity = entities[i];
    nlohmann::json ent_obj = nlohmann::json::object();

    nlohmann::json parent_json = nullptr;
    if (const auto *hi = world.TryGet<mosaic::ecs::HierarchyComponent>(entity)) {
      if (hi->parent.IsValid()) {
        const auto pit = entity_to_index.find(EntityKey(hi->parent));
        if (pit != entity_to_index.end()) {
          parent_json = pit->second;
        }
      }
    }
    ent_obj["parent"] = std::move(parent_json);

    nlohmann::json comps_json = nlohmann::json::object();
    for (const std::unique_ptr<serialize::ComponentTypeDesc> &type : registry.Types()) {
      if (!type->write_json)
        continue;
      Result<JsonValue> data = type->write_json(world, entity);
      if (!data) {
        return std::unexpected(std::move(data.error()));
      }
      if (data->IsNull())
        continue;
      nlohmann::json &fields = JsonAccess::Raw(*data);
      for (const serialize::ComponentFieldDesc &field : type->fields) {
        if (field.type != serialize::ComponentFieldType::EntityRef || !fields.is_object())
          continue;
        const auto *component = static_cast<const u8 *>(type->get_const(world, entity));
        fields[field.name] =
            index_of(*reinterpret_cast<const mosaic::ecs::Entity *>(component + field.offset));
      }
      comps_json[type->stable_name] = nlohmann::json{
          {"version", type->schema_version},
          {"data", std::move(fields)},
      };
    }
    ent_obj["components"] = std::move(comps_json);

    nlohmann::json relations_json = nlohmann::json::object();
    for (const serialize::RelationTypeDesc &relation : registry.Relations()) {
      if (relation.relation_id == mosaic::ecs::RelationIdFor<mosaic::ecs::ChildOf>())
        continue;
      std::vector<size_t> targets;
      for (const mosaic::ecs::Entity target : world.TargetsById(relation.relation_id, entity)) {
        if (const nlohmann::json index = index_of(target); !index.is_null())
          targets.push_back(index.get<size_t>());
      }
      if (targets.empty())
        continue;
      std::ranges::sort(targets);
      relations_json[relation.stable_name] = targets;
    }
    if (!relations_json.empty())
      ent_obj["relations"] = std::move(relations_json);
    entities_json.push_back(std::move(ent_obj));
  }

  for (const std::unique_ptr<serialize::ComponentTypeDesc> &type : registry.Types()) {
    /* "parent" stores the hierarchy, and world transforms are computed. */
    if (type->write_json ||
        type->type_id == mosaic::ecs::ComponentIdFor<ecs::HierarchyComponent>() ||
        type->type_id == mosaic::ecs::ComponentIdFor<ecs::WorldTransformComponent>())
      continue;
    const auto count = std::ranges::count_if(entities, [&](mosaic::ecs::Entity entity) {
      return type->get_const(world, entity) != nullptr;
    });
    if (count > 0) {
      MOSAIC_LOG_WARN(logcat::LogScene,
                      "Component '{}' has no JSON form and was not saved, on {} entities",
                      type->stable_name, count);
    }
  }
  if (outside_references > 0u) {
    MOSAIC_LOG_WARN(logcat::LogScene,
                    "{} references to entities that are not being saved were left empty",
                    outside_references);
  }

  return JsonAccess::Adopt(nlohmann::json{
      {"schema_version", kSceneDocumentVersion},
      {"packs", std::move(packs_json)},
      {"entities", std::move(entities_json)},
  });
}

} /* namespace mosaic::scene */
