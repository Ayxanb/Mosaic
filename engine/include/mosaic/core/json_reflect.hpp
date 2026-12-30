#pragma once

#include <mosaic/base/error.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/base/reflect.hpp>

#include <span>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include <glm/ext/quaternion_float.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace mosaic::core {

/// Integer kinds are read and written by width through memcpy, so an enum field maps to the kind of
/// its underlying type without aliasing through it. Vec2/3/4 are JSON number arrays; Quat is [w, x,
/// y, z]. Object = a nested REFLECT'd struct field, emitted as a named JSON object. Text = a type
/// with a TextCodec, such as a MOSAIC_REFLECT_ENUM'd enum. Unsupported fields fail the read or
/// write.
enum class JsonFieldType : u8 {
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
  String,
  Vec2,
  Vec3,
  Vec4,
  Quat,
  Array,
  Object,
  Text,
  Unsupported
};

struct JsonFieldView;

/// Type-erased std::vector access for JsonFieldType::Array. `element_fields` appends the views of
/// element `index`: exactly one view with name == nullptr for a scalar element (emitted as a bare
/// JSON value), several named views for a REFLECT'd element (emitted as a JSON object). Views point
/// into vector storage - build them only after `resize`.
struct JsonArrayOps {
  u64 (*size)(const void *vec);
  void (*resize)(void *vec, u64 n);
  void (*element_fields)(void *vec, u64 index, std::vector<JsonFieldView> &out);
  void (*read_element_fields)(const void *vec, u64 index,
                              std::vector<JsonFieldView> &out) = nullptr;
};

/// Type-erased TextCodec for JsonFieldType::Text.
struct JsonTextOps {
  bool (*write)(const void *value, std::string &out);
  /// `value` may be null to check `text` without storing it.
  bool (*read)(std::string_view text, void *value);
};

/// Non-owning view of one field. The name and values must outlive the I/O call. `ptr` points at
/// writable storage. Read-only views use `read_ptr` instead. `default_ptr` (SaveJsonFields only,
/// may be null) points at the same field in a default-constructed T - a non-finite float writes as
/// that default instead of 0 when present, matching every hand-rolled settings writer's existing
/// NaN-clamp contract.
struct JsonFieldView {
  const char *name;
  JsonFieldType type;
  void *ptr;
  const void *default_ptr = nullptr;
  const JsonArrayOps *array_ops = nullptr; // set iff type == Array
  /// set iff type == Object: appends the nested struct's named field views
  void (*object_fields)(void *obj, std::vector<JsonFieldView> &out) = nullptr;
  const void *read_ptr = nullptr;
  void (*read_object_fields)(const void *obj, std::vector<JsonFieldView> &out) = nullptr;
  const JsonTextOps *text_ops = nullptr; // set iff type == Text

  [[nodiscard]] const void *ReadPointer() const { return read_ptr ? read_ptr : ptr; }
};

/// The actual I/O, defined in json_reflect.cpp. Saving replaces the file atomically. A non-finite
/// float writes as its default_ptr value (or 0 if null) rather than JSON null. Loads validate every
/// present field before applying any: a wrong-typed or out-of-range value fails the whole load and
/// leaves all fields untouched; unknown and missing keys are ignored (missing fields keep their
/// pre-call value).
[[nodiscard]] MOSAIC_CORE_API VoidResult SaveJsonFields(std::span<const JsonFieldView> fields,
                                                        PathArg path);
[[nodiscard]] MOSAIC_CORE_API VoidResult LoadJsonFields(std::span<const JsonFieldView> fields,
                                                        PathArg path);

/// Same contracts against an in-memory DOM (component codecs, prefab payloads). `object` must be a
/// JSON object; `origin` prefixes the failing field path in the error ("type mismatch in
/// '<origin>.<field>'").
[[nodiscard]] MOSAIC_CORE_API Result<JsonValue>
WriteJsonObject(std::span<const JsonFieldView> fields);
[[nodiscard]] MOSAIC_CORE_API VoidResult ReadJsonObject(std::span<const JsonFieldView> fields,
                                                        JsonView object, std::string_view origin);

/// True when no field, nested field or vector element is Unsupported. Vectors behind the views may
/// be resized, so pass views of a scratch instance.
[[nodiscard]] MOSAIC_CORE_API bool AllFieldsSupported(std::span<const JsonFieldView> fields);

/// Same load contract, but from already-read text - for manifests that arrive through the
/// VFS/archive overlay rather than a loose file. `origin` names the source in returned error
/// messages.
[[nodiscard]] MOSAIC_CORE_API VoidResult LoadJsonFieldsFromText(
    std::span<const JsonFieldView> fields, std::string_view text, std::string_view origin);

/// Dynamic flat {key: "text"} object (localization tables etc.) where the keys are data, not a
/// REFLECT'd schema. Non-string values are skipped; a non-object root fails.
[[nodiscard]] MOSAIC_CORE_API VoidResult
LoadJsonStringMap(std::unordered_map<std::string, std::string> &out, std::string_view text,
                  std::string_view origin);
[[nodiscard]] MOSAIC_CORE_API VoidResult LoadJsonStringMap(
    mosaic::base::StringMap<std::string> &out, std::string_view text, std::string_view origin);

/// Load a document whose ROOT is a JSON array (not an object) into the vector behind `array_view`
/// (type must be Array). Use via LoadJsonArrayText<T>.
[[nodiscard]] MOSAIC_CORE_API VoidResult LoadJsonRootArray(const JsonFieldView &array_view,
                                                           std::string_view text,
                                                           std::string_view origin);

template <typename F> constexpr JsonFieldType JsonFieldTypeOf() {
  if constexpr (TextCodec<F>::enabled)
    return JsonFieldType::Text;
  else if constexpr (std::is_same_v<F, f32>)
    return JsonFieldType::F32;
  else if constexpr (std::is_same_v<F, f64>)
    return JsonFieldType::F64;
  else if constexpr (std::is_same_v<F, bool>)
    return JsonFieldType::Bool;
  else if constexpr (std::is_enum_v<F>)
    return JsonFieldTypeOf<std::underlying_type_t<F>>();
  else if constexpr (std::is_integral_v<F>) {
    static_assert(sizeof(F) == 1 || sizeof(F) == 2 || sizeof(F) == 4 || sizeof(F) == 8);
    constexpr JsonFieldType kSigned[] = {JsonFieldType::I8, JsonFieldType::I16, JsonFieldType::I32,
                                         JsonFieldType::I64};
    constexpr JsonFieldType kUnsigned[] = {JsonFieldType::U8, JsonFieldType::U16,
                                           JsonFieldType::U32, JsonFieldType::U64};
    constexpr u32 kIndex = sizeof(F) == 1 ? 0u : sizeof(F) == 2 ? 1u : sizeof(F) == 4 ? 2u : 3u;
    return std::is_signed_v<F> ? kSigned[kIndex] : kUnsigned[kIndex];
  } else if constexpr (std::is_same_v<F, std::string>)
    return JsonFieldType::String;
  else if constexpr (std::is_same_v<F, glm::vec2>)
    return JsonFieldType::Vec2;
  else if constexpr (std::is_same_v<F, glm::vec3>)
    return JsonFieldType::Vec3;
  else if constexpr (std::is_same_v<F, glm::vec4>)
    return JsonFieldType::Vec4;
  else if constexpr (std::is_same_v<F, glm::quat>)
    return JsonFieldType::Quat;
  else if constexpr (VecElem<F>::is)
    return JsonFieldType::Array;
  else if constexpr (kHasReflect<F>)
    return JsonFieldType::Object;
  else
    return JsonFieldType::Unsupported;
}

template <typename T, typename Fn> void ForEachJsonField(T &value, Fn &&fn);
template <typename Ref> JsonFieldView MakeJsonFieldView(const char *name, Ref &ref);

template <typename E> void AppendJsonElementFields(E &elem, std::vector<JsonFieldView> &out) {
  if constexpr (kHasReflect<std::remove_const_t<E>>)
    ForEachJsonField(elem, [&](JsonFieldView v) { out.push_back(v); });
  else
    out.push_back(MakeJsonFieldView(nullptr, elem));
}

template <typename F> const JsonTextOps &JsonTextOpsFor() {
  static constexpr JsonTextOps kOps{[](const void *value, std::string &out) {
                                      return TextCodec<F>::Write(*static_cast<const F *>(value),
                                                                 out);
                                    },
                                    [](std::string_view text, void *value) {
                                      F parsed{};
                                      if (!TextCodec<F>::Read(text, parsed))
                                        return false;
                                      if (value)
                                        *static_cast<F *>(value) = parsed;
                                      return true;
                                    }};
  return kOps;
}

template <typename O> void JsonObjectFieldsFor(void *obj, std::vector<JsonFieldView> &out) {
  ForEachJsonField(*static_cast<O *>(obj), [&](JsonFieldView v) { out.push_back(v); });
}

template <typename O>
void ReadJsonObjectFieldsFor(const void *obj, std::vector<JsonFieldView> &out) {
  ForEachJsonField(*static_cast<const O *>(obj), [&](JsonFieldView v) { out.push_back(v); });
}

template <typename V> const JsonArrayOps &JsonArrayOpsFor() {
  static constexpr JsonArrayOps kOps{
      [](const void *vec) -> u64 { return static_cast<const V *>(vec)->size(); },
      [](void *vec, u64 n) { static_cast<V *>(vec)->resize(n); },
      [](void *vec, u64 index, std::vector<JsonFieldView> &out) {
        AppendJsonElementFields((*static_cast<V *>(vec))[index], out);
      },
      [](const void *vec, u64 index, std::vector<JsonFieldView> &out) {
        AppendJsonElementFields((*static_cast<const V *>(vec))[index], out);
      }};
  return kOps;
}

template <typename Ref> JsonFieldView MakeJsonFieldView(const char *name, Ref &ref) {
  using F = std::remove_const_t<Ref>;
  JsonFieldView v{name, JsonFieldTypeOf<F>(), nullptr};
  if constexpr (std::is_const_v<Ref>)
    v.read_ptr = &ref;
  else
    v.ptr = &ref;
  if constexpr (TextCodec<F>::enabled)
    v.text_ops = &JsonTextOpsFor<F>();
  else if constexpr (VecElem<F>::is)
    v.array_ops = &JsonArrayOpsFor<F>();
  else if constexpr (kHasReflect<F>) {
    v.object_fields = &JsonObjectFieldsFor<F>;
    v.read_object_fields = &ReadJsonObjectFieldsFor<F>;
  }
  return v;
}

/// Visits T's REFLECT list as erased JSON fields: the same list the binary codec and the type
/// registry use.
template <typename T, typename Fn> void ForEachJsonField(T &value, Fn &&fn) {
  Reflect<std::remove_const_t<T>>::ForEachField(
      value, [&](const char *name, auto &ref, FieldHint) { fn(MakeJsonFieldView(name, ref)); });
}

template <typename T> [[nodiscard]] VoidResult SaveJson(const T &value, PathArg path) {
  static const T kDefaults{};
  std::vector<JsonFieldView> fields;
  std::vector<const void *> default_ptrs;
  ForEachJsonField(value, [&](JsonFieldView v) { fields.push_back(v); });
  ForEachJsonField(kDefaults, [&](JsonFieldView v) { default_ptrs.push_back(v.ReadPointer()); });
  for (u64 i = 0; i < fields.size(); ++i)
    fields[i].default_ptr = default_ptrs[i];
  return SaveJsonFields(fields, std::move(path));
}

template <typename T>
  requires(!std::is_const_v<T>)
[[nodiscard]] VoidResult LoadJson(T &value, PathArg path) {
  std::vector<JsonFieldView> fields;
  ForEachJsonField(value, [&](JsonFieldView v) { fields.push_back(v); });
  return LoadJsonFields(fields, std::move(path));
}

template <typename T>
  requires(!std::is_const_v<T>)
[[nodiscard]] VoidResult LoadJsonText(T &value, std::string_view text, std::string_view origin) {
  std::vector<JsonFieldView> fields;
  ForEachJsonField(value, [&](JsonFieldView v) { fields.push_back(v); });
  return LoadJsonFieldsFromText(fields, text, origin);
}

template <typename T>
[[nodiscard]] VoidResult LoadJsonArrayText(std::vector<T> &out, std::string_view text,
                                           std::string_view origin) {
  JsonFieldView v{nullptr, JsonFieldType::Array, &out};
  v.array_ops = &JsonArrayOpsFor<std::vector<T>>();
  return LoadJsonRootArray(v, text, origin);
}

} // namespace mosaic::core
