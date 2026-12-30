#pragma once

// Type-erased component and relation descriptors for serialization and module
// reload. Their callbacks belong to the module that describes the type.

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/core/json_reflect.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/ecs/asset_guid.hpp>
#include <mosaic/ecs/ecs.hpp>
#include <mosaic/ecs/relations.hpp>
#include <mosaic/ecs/reflect_codec.hpp> // recursive codec for std::vector / nested-struct fields
#include <mosaic/ecs/world.hpp> // DescribeComponent<T> calls ecs::World's template members - needs the complete type

#include <glm/gtc/quaternion.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace mosaic::serialize {

/// Component capability flags, stored in ComponentTypeDesc::flags for the application;
/// serialization does not filter on them.
inline constexpr u32 kCompSnapshot = 0x1u;
inline constexpr u32 kCompReflectSerialize = 0x10u;

/// Encoding of a reflected field in binary blobs; the values are stored, so append only.
enum class ComponentFieldType : u8 {
  F32,
  F64,
  I8,
  I16,
  I32,
  I64,
  U8,
  U16,
  U32,
  U64,
  Bool,
  Vec2,
  Vec3,
  Vec4,
  Quat,
  EntityRef, // ecs::Entity
  String,    // std::string
  Path,      // std::string hinted as a path; encoded like String
  Blob,      // trivially-copyable fallback (un-MOSAIC_REFLECT_ENUM'd enums, small structs)
  Enum,      // a MOSAIC_REFLECT_ENUM'd enum - serialized by enumerator NAME hash, not raw
             // value, so reordering the MOSAIC_REFLECT_ENUM list can never change what a
             // saved value deserializes to (see enum_hash/enum_from_hash below).
  AssetRef,  // Bare 128-bit AssetGuid. Resolving AssetRef wrappers use the blob
             // codec.
  Array,     // std::vector<E>, OR a non-trivially-copyable REFLECT'd struct field
             // (E / the struct's own fields: POD / string / Entity / nested
             // REFLECT'd struct) - codec-encoded either way via the same
             // array_write/array_read pair, since ecs::codec::WriteValue/ReadValue
             // already dispatch generically on kHasReflect<F> regardless of whether
             // F is itself a vector.
};

/// One reflected field of a component.
struct ComponentFieldDesc {
  std::string name;
  u64 name_hash = 0; // FNV-1a 64 of name
  ComponentFieldType type = ComponentFieldType::Blob;
  u32 offset = 0; // byte offset inside the component
  u32 size = 0;   // in-memory sizeof of the field
  FieldMeta meta; ///< Its strings live in the module that described the component.

  /// Array fields only: codec read/write of the std::vector value at `field_ptr`
  /// (component base + offset). Null for non-array fields. `remap` (nullable)
  /// translates nested Entity fields to/from save-slots - see CodecEntityRemap.
  ///
  void (*array_write)(const void *field_ptr, std::vector<u8> &out,
                      const ecs::codec::CodecEntityRemap *remap) = nullptr;
  bool (*array_read)(void *field_ptr, const u8 *data, u64 size,
                     const ecs::codec::CodecEntityRemap *remap) = nullptr;

  /// Enum fields only: FNV-1a 64 hash of the current value's MOSAIC_REFLECT_ENUM name
  /// (0 if the value has no registered name), and the reverse - write the value
  /// whose name hashes to `hash`, leaving the field untouched if nothing
  /// matches. Null for non-enum fields.
  u64 (*enum_hash)(const void *field_ptr) = nullptr;
  void (*enum_from_hash)(void *field_ptr, u64 hash) = nullptr;
  /// Enum fields and lists of enums: every MOSAIC_REFLECT_ENUM name in declaration order.
  /// ComponentNameHash of a name is the hash the two functions above use.
  std::vector<std::string> enumerators;
  /// std::vector fields only: the JSON form of a new element. Fails when elements have none.
  Result<JsonValue> (*default_element)() = nullptr;
};

/// Type-erased description of a component type. Its function pointers point into the module that
/// described it.
struct ComponentTypeDesc {
  std::string stable_name;  // on-disk identifier - NEVER change it
  std::string display_name; // Human-readable component label.
  std::string group;        // Metadata category.
  u32 type_id = 0;          // ecs::ComponentIdFor<T>() - process-global runtime id;
                            // never persisted
  u32 size = 0, align = 0;
  u32 flags = 0;                      // kComp* bits
  u32 schema_version = 1u;            // monotonically increasing schema rev
  u64 schema_hash = 0;                // hash over (name,type,offset,size)
  u16 owner_module = kEngineModuleId; // engine; game modules use their id
  bool is_tag = false;                // true for zero-field marker/tag types
  std::vector<ComponentFieldDesc> fields;
  /// Precomputed O(1) lookup from field name_hash -> index in `fields`.
  std::unordered_map<u64, std::size_t> field_map;

  /// Rebuilds field_map after `fields` changes.
  void RebuildFieldMap() {
    field_map.clear();
    field_map.reserve(fields.size());
    for (std::size_t i = 0u; i < fields.size(); ++i) {
      field_map.try_emplace(fields[i].name_hash, i);
    }
  }

  /// Field by name hash, or null.
  [[nodiscard]] const ComponentFieldDesc *FindField(u64 name_hash) const noexcept {
    const auto it = field_map.find(name_hash);
    if (it != field_map.end() && it->second < fields.size()) {
      return &fields[it->second];
    }
    return nullptr;
  }

  [[nodiscard]] const ComponentFieldDesc *FindField(std::string_view name) const noexcept {
    return FindField(base::Fnv1a64(name));
  }

  /// Type-erased ops - function pointers into the OWNING module.
  void *(*add)(ecs::World &, ecs::Entity) = nullptr; // get-or-add, default-init
  void *(*get)(ecs::World &, ecs::Entity) = nullptr;
  bool (*has)(ecs::World &, ecs::Entity) = nullptr;
  void (*remove)(ecs::World &, ecs::Entity) = nullptr;
  const void *(*get_const)(const ecs::World &, ecs::Entity) = nullptr;
  ecs::World::DefaultComponent (*batch_default)() = nullptr;

  /// Typed component access hides storage internals.
  std::vector<ecs::Entity> (*entities)(const ecs::World &) = nullptr;

  /// JSON form used by scenes and prefabs. DescribeComponent fills both when
  /// every reflected field has a JSON representation; replace them for a custom
  /// layout. `read_json` adds or replaces the component, from a view that is
  /// valid only during the call. `write_json` returns JsonValue::Null() when the
  /// entity lacks it. A type without them is saved in binary world state only.
  /// ecs::Entity fields are not part of this form: writing leaves them out, and
  /// reading keeps what the entity's component had. Scenes and prefabs store
  /// them next to the other fields, as indices into the document.
  std::function<VoidResult(ecs::World &, ecs::Entity, JsonView)> read_json;
  std::function<Result<JsonValue>(const ecs::World &, ecs::Entity)> write_json;
};

/// A content pack and the version a scene was saved with.
struct PackVersionRecord {
  std::string id;
  std::string version;

  bool operator==(const PackVersionRecord &) const = default;
};

/// Rewrites component JSON from one schema version to another in place.
using ComponentMigratorFn = std::function<VoidResult(JsonValue &component_json)>;

/// Per-component schema migration steps, chained into the shortest path between two versions. Not
/// thread-safe.
class SchemaMigratorRegistry {
public:
  SchemaMigratorRegistry() = default;

  /// Adds one step, owned by CurrentModuleId(). Fails for an empty name, a null callback, equal
  /// versions or a step that already exists.
  [[nodiscard]] MOSAIC_SERIALIZE_API VoidResult Register(std::string_view component_name,
                                                         u32 from_version, u32 to_version,
                                                         ComponentMigratorFn fn);

  using MigrationPlan = std::vector<ComponentMigratorFn>;

  /// The steps from `current_version` to `target_version`, empty when equal. Fails when no path is
  /// registered.
  [[nodiscard]] MOSAIC_SERIALIZE_API Result<MigrationPlan>
  ResolveMigrationPath(std::string_view component_name, u32 current_version,
                       u32 target_version) const;

  /// Applies the path to `component_json` and returns the number of steps. On any error
  /// `component_json` is unchanged.
  [[nodiscard]] MOSAIC_SERIALIZE_API Result<u32> Migrate(std::string_view component_name,
                                                         u32 current_version, u32 target_version,
                                                         JsonValue &component_json) const;

  /// Drops every migrator registered while `module_id` was current.
  MOSAIC_SERIALIZE_API void UnregisterModule(u16 module_id);

private:
  struct MigrationEdge {
    u32 to_version = 0u;
    u16 owner_module = kEngineModuleId;
    ComponentMigratorFn fn;
  };

  base::StringMap<std::unordered_map<u32, std::vector<MigrationEdge>>> edges_;
};

/// Serializable description of a relation kind.
struct RelationTypeDesc {
  std::string stable_name; // on-disk identifier -- NEVER change it
  ecs::RelationId relation_id = ecs::kInvalidRelationId;
  u16 owner_module = kEngineModuleId;
};

/// Describes Rel as owned by the current module.
template <typename Rel>
[[nodiscard]] RelationTypeDesc DescribeRelation(std::string_view stable_name) {
  return RelationTypeDesc{
      .stable_name = std::string(stable_name),
      .relation_id = ecs::RelationIdFor<Rel>(),
      .owner_module = CurrentModuleId(),
  };
}

/// Hot-reload snapshot of every instance of one component type, with its field table, replacing
/// `out`. Entities are stored raw, so it is only valid within the same world and session.
MOSAIC_SERIALIZE_API void SaveComponentsToBlob(ecs::World &, const ComponentTypeDesc &,
                                               std::vector<u8> &out);
/// Restores a SaveComponentsToBlob() snapshot onto owners that are still alive, matching fields by
/// name hash and type: new fields keep their defaults, removed ones are dropped, and so are, with a
/// warning, those whose type changed. Returns the number of records applied, 0 for a malformed
/// blob. Uses desc.add, so storage is recreated by the current descriptor's module.
MOSAIC_SERIALIZE_API u32 LoadComponentsFromBlob(ecs::World &, const ComponentTypeDesc &,
                                                std::span<const u8> blob);

[[nodiscard]] constexpr u64 ComponentNameHash(std::string_view s) noexcept {
  return base::Fnv1a64(s);
}

/// Blob encoding chosen for a field of type F.
template <typename F> constexpr ComponentFieldType FieldTypeOf(FieldHint hint) {
  if constexpr (std::is_same_v<F, std::string>)
    return hint == FieldHint::Path ? ComponentFieldType::Path : ComponentFieldType::String;
  else if constexpr (std::is_same_v<F, ecs::Entity>)
    return ComponentFieldType::EntityRef;
  else if constexpr (std::is_same_v<F, f32>)
    return ComponentFieldType::F32;
  else if constexpr (std::is_same_v<F, f64>)
    return ComponentFieldType::F64;
  else if constexpr (std::is_same_v<F, bool>)
    return ComponentFieldType::Bool;
  else if constexpr (std::is_same_v<F, i8>)
    return ComponentFieldType::I8;
  else if constexpr (std::is_same_v<F, i16>)
    return ComponentFieldType::I16;
  else if constexpr (std::is_same_v<F, i32>)
    return ComponentFieldType::I32;
  else if constexpr (std::is_same_v<F, i64>)
    return ComponentFieldType::I64;
  else if constexpr (std::is_same_v<F, u8>)
    return ComponentFieldType::U8;
  else if constexpr (std::is_same_v<F, u16>)
    return ComponentFieldType::U16;
  else if constexpr (std::is_same_v<F, u32>)
    return ComponentFieldType::U32;
  else if constexpr (std::is_same_v<F, u64>)
    return ComponentFieldType::U64;
  else if constexpr (std::is_same_v<F, glm::vec2>)
    return ComponentFieldType::Vec2;
  else if constexpr (std::is_same_v<F, glm::vec3>)
    return ComponentFieldType::Vec3;
  else if constexpr (std::is_same_v<F, glm::vec4>)
    return ComponentFieldType::Vec4;
  else if constexpr (std::is_same_v<F, glm::quat>)
    return ComponentFieldType::Quat;
  else if constexpr (std::is_same_v<F, assets::AssetGuid>)
    return ComponentFieldType::AssetRef;
  else if constexpr (std::is_enum_v<F> && EnumReflect<F>::reflected)
    return ComponentFieldType::Enum;
  else {
    static_assert(std::is_trivially_copyable_v<F>,
                  "Registry component fields must be std::string, ecs::Entity, "
                  "or trivially copyable");
    return ComponentFieldType::Blob;
  }
}

/// JSON views of T's fields other than ecs::Entity ones.
template <typename T> [[nodiscard]] std::vector<core::JsonFieldView> ComponentJsonFields(T &value) {
  std::vector<core::JsonFieldView> fields;
  Reflect<std::remove_const_t<T>>::ForEachField(value, [&](const char *name, auto &ref, FieldHint) {
    if constexpr (!std::is_same_v<std::remove_cvref_t<decltype(ref)>, ecs::Entity>)
      fields.push_back(core::MakeJsonFieldView(name, ref));
  });
  return fields;
}

/// Reads a JSON object into a T that is default-constructed except for the ecs::Entity fields, and
/// sets it on `entity`.
template <typename T>
[[nodiscard]] VoidResult ReadReflectedJson(ecs::World &world, ecs::Entity entity, JsonView data,
                                           std::string_view origin) {
  T parsed{};
  if (const T *current = world.TryGet<T>(entity)) {
    std::vector<ecs::Entity> references;
    const auto visit = [](auto &value, auto &&fn) {
      Reflect<T>::ForEachField(value, [&](const char *, auto &ref, FieldHint) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(ref)>, ecs::Entity>)
          fn(ref);
      });
    };
    visit(*current, [&](const ecs::Entity &ref) { references.push_back(ref); });
    visit(parsed, [&, i = std::size_t{0}](ecs::Entity &ref) mutable { ref = references[i++]; });
  }
  MOSAIC_TRY(core::ReadJsonObject(ComponentJsonFields(parsed), data, origin));
  world.Set<T>(entity, std::move(parsed));
  return {};
}

/// JSON object of the entity's T, or JsonValue::Null() when it has none.
template <typename T>
[[nodiscard]] Result<JsonValue> WriteReflectedJson(const ecs::World &world, ecs::Entity entity) {
  const T *component = world.TryGet<T>(entity);
  if (!component)
    return JsonValue::Null();
  return core::WriteJsonObject(ComponentJsonFields(*component));
}

/// JSON form of a value-initialized element of the vector type V, or of the first name of an enum,
/// which need not have one for zero.
template <typename V> [[nodiscard]] Result<JsonValue> DefaultElementJson() {
  V list(1u);
  using E = typename V::value_type;
  if constexpr (std::is_enum_v<E> && EnumReflect<E>::reflected) {
    if (!EnumReflect<E>::Entries().empty())
      list[0] = EnumReflect<E>::Entries()[0].value;
  }
  const core::JsonFieldView view = core::MakeJsonFieldView("list", list);
  MOSAIC_TRY_ASSIGN(const JsonValue object, core::WriteJsonObject({&view, 1u}));
  return object.Find("list")->At(0u).Clone();
}

/// Names of a reflected enum in declaration order.
template <typename E> [[nodiscard]] std::vector<std::string> EnumeratorNames() {
  std::vector<std::string> names;
  for (const EnumEntry<E> &entry : EnumReflect<E>::Entries())
    names.emplace_back(entry.name);
  return names;
}

/// Build a full descriptor for T, owned by the current module. Instantiate this in the module that
/// OWNS the component type - the op thunks must live in that module's code. Requires a REFLECT list
/// for T when you want fields (inspector/serialize/reload state); without one the component still
/// registers but is opaque.
template <typename T>
ComponentTypeDesc DescribeComponent(std::string_view stable_name, std::string_view display_name,
                                    std::string_view group, u32 flags) {
  ComponentTypeDesc d;
  d.stable_name = stable_name;
  d.display_name = display_name;
  d.group = group;
  d.flags = flags;
  d.type_id = ecs::ComponentIdFor<T>();
  d.size = sizeof(T);
  d.align = alignof(T);
  d.is_tag = std::is_empty_v<T>;
  d.owner_module = CurrentModuleId();

  d.add = [](ecs::World &s, ecs::Entity e) -> void * {
    return s.Has<T>(e) ? &s.Get<T>(e) : &s.Add<T>(e);
  };
  d.get = [](ecs::World &s, ecs::Entity e) -> void * { return s.TryGet<T>(e); };
  d.has = [](ecs::World &s, ecs::Entity e) { return s.Has<T>(e); };
  d.remove = [](ecs::World &s, ecs::Entity e) { s.Remove<T>(e); };
  d.get_const = [](const ecs::World &s, ecs::Entity e) -> const void * { return s.TryGet<T>(e); };
  d.batch_default = &ecs::World::DescribeDefaultComponent<T>;
  d.entities = [](const ecs::World &s) {
    std::vector<ecs::Entity> out;
    out.reserve(s.ComponentCount<T>());
    for (auto [e, comp] : s.View<const T>()) {
      (void)comp;
      out.push_back(e);
    }
    return out;
  };

  if constexpr (requires { Reflect<T>::name; }) {
    T dummy{};
    Reflect<T>::ForEachField(dummy, [&](const char *name, auto &ref, const FieldMeta &meta) {
      using F = std::remove_reference_t<decltype(ref)>;
      ComponentFieldDesc f;
      f.name = name;
      f.name_hash = ComponentNameHash(name);
      f.offset = static_cast<u32>(reinterpret_cast<const u8 *>(&ref) -
                                  reinterpret_cast<const u8 *>(&dummy));
      f.size = sizeof(F);
      f.meta = meta;
      if constexpr (VecElem<F>::is || kHasReflect<F>) {
        f.type = ComponentFieldType::Array;
        f.array_write = [](const void *fp, std::vector<u8> &out,
                           const ecs::codec::CodecEntityRemap *remap) {
          ecs::codec::WriteValue<F>(out, *static_cast<const F *>(fp), remap);
        };
        f.array_read = [](void *fp, const u8 *dd, u64 nn,
                          const ecs::codec::CodecEntityRemap *remap) -> bool {
          u64 c = 0;
          return ecs::codec::ReadValue<F>(dd, nn, c, *static_cast<F *>(fp), remap);
        };
        if constexpr (VecElem<F>::is) {
          using E = typename VecElem<F>::type;
          f.default_element = &DefaultElementJson<F>;
          if constexpr (std::is_enum_v<E> && EnumReflect<E>::reflected)
            f.enumerators = EnumeratorNames<E>();
        }
      } else {
        static_assert(sizeof(F) <= 0xffffu, "MOSW stores the size of an inline field in 16 bits; "
                                            "use a std::vector for larger data");
        f.type = FieldTypeOf<F>(meta.hint);
        if constexpr (std::is_enum_v<F> && EnumReflect<F>::reflected) {
          f.enumerators = EnumeratorNames<F>();
          f.enum_hash = [](const void *fp) -> u64 {
            const char *nm = EnumName<F>(*static_cast<const F *>(fp));
            return nm[0] ? ComponentNameHash(nm) : 0u;
          };
          f.enum_from_hash = [](void *fp, u64 hash) {
            for (const EnumEntry<F> &e : EnumReflect<F>::Entries())
              if (ComponentNameHash(e.name) == hash) {
                *static_cast<F *>(fp) = e.value;
                return;
              }
          };
        }
      }
      d.fields.push_back(std::move(f));
    });

    u64 h = base::kFnv1a64Offset;
    const auto mix = [&h](u64 v) { h = base::HashCombine64(h, v); };
    for (const ComponentFieldDesc &f : d.fields) {
      mix(f.name_hash);
      mix(static_cast<u64>(f.type));
      mix((static_cast<u64>(f.offset) << 32) | f.size);
    }
    d.schema_hash = h;
    if (d.fields.empty())
      d.is_tag = true;
    d.RebuildFieldMap();

    if (core::AllFieldsSupported(ComponentJsonFields(dummy))) {
      d.read_json = [origin = d.stable_name](ecs::World &world, ecs::Entity entity, JsonView data) {
        return ReadReflectedJson<T>(world, entity, data, origin);
      };
      d.write_json = &WriteReflectedJson<T>;
    }
  } else if constexpr (std::is_empty_v<T>) {
    d.read_json = [](ecs::World &world, ecs::Entity entity, JsonView) -> VoidResult {
      if (!world.Has<T>(entity))
        world.Add<T>(entity);
      return {};
    };
    d.write_json = [](const ecs::World &world, ecs::Entity entity) -> Result<JsonValue> {
      return world.Has<T>(entity) ? JsonValue::Object() : JsonValue::Null();
    };
  }
  return d;
}

} // namespace mosaic::serialize
