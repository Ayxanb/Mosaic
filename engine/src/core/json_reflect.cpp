#include <mosaic/core/json_reflect.hpp>
#include <mosaic/platform/filesystem.hpp>

#include <cmath>
#include <cstring>
#include <limits>

#include <mosaic_internal/bounded_json.hpp>
#include <mosaic_internal/json_access.hpp>

namespace mosaic::core {

using mosaic::detail::JsonAccess;

namespace {

f32 FiniteOr(f32 v, const void *default_ptr) {
  return std::isfinite(v) ? v : (default_ptr ? *static_cast<const f32 *>(default_ptr) : 0.0f);
}
f64 FiniteOr(f64 v, const void *default_ptr) {
  return std::isfinite(v) ? v : (default_ptr ? *static_cast<const f64 *>(default_ptr) : 0.0);
}

/* Width in bytes of an integer kind (0 for non-integers). */
constexpr u32 IntWidth(JsonFieldType t) {
  switch (t) {
  case JsonFieldType::I8:
  case JsonFieldType::U8:
    return 1u;
  case JsonFieldType::I16:
  case JsonFieldType::U16:
    return 2u;
  case JsonFieldType::I32:
  case JsonFieldType::U32:
    return 4u;
  case JsonFieldType::I64:
  case JsonFieldType::U64:
    return 8u;
  default:
    return 0u;
  }
}

constexpr bool IntSigned(JsonFieldType t) {
  return t == JsonFieldType::I8 || t == JsonFieldType::I16 || t == JsonFieldType::I32 ||
         t == JsonFieldType::I64;
}

/* Number of f32 components of a vector kind (0 for non-vectors). */
constexpr u32 VecDims(JsonFieldType t) {
  switch (t) {
  case JsonFieldType::Vec2:
    return 2u;
  case JsonFieldType::Vec3:
    return 3u;
  case JsonFieldType::Vec4:
  case JsonFieldType::Quat:
    return 4u;
  default:
    return 0u;
  }
}

i64 LoadSigned(const void *p, u32 width) {
  switch (width) {
  case 1u: {
    i8 v;
    std::memcpy(&v, p, 1u);
    return v;
  }
  case 2u: {
    i16 v;
    std::memcpy(&v, p, 2u);
    return v;
  }
  case 4u: {
    i32 v;
    std::memcpy(&v, p, 4u);
    return v;
  }
  default: {
    i64 v;
    std::memcpy(&v, p, 8u);
    return v;
  }
  }
}

u64 LoadUnsigned(const void *p, u32 width) {
  u64 v = 0;
  switch (width) {
  case 1u: {
    u8 n;
    std::memcpy(&n, p, 1u);
    v = n;
    break;
  }
  case 2u: {
    u16 n;
    std::memcpy(&n, p, 2u);
    v = n;
    break;
  }
  case 4u: {
    u32 n;
    std::memcpy(&n, p, 4u);
    v = n;
    break;
  }
  default:
    std::memcpy(&v, p, 8u);
    break;
  }
  return v;
}

/* Stores the low `width` bytes of a range-checked value (two's complement
   truncation keeps the sign for signed kinds). */
void StoreInt(void *p, u32 width, u64 bits) {
  switch (width) {
  case 1u: {
    const u8 n = static_cast<u8>(bits);
    std::memcpy(p, &n, 1u);
    break;
  }
  case 2u: {
    const u16 n = static_cast<u16>(bits);
    std::memcpy(p, &n, 2u);
    break;
  }
  case 4u: {
    const u32 n = static_cast<u32>(bits);
    std::memcpy(p, &n, 4u);
    break;
  }
  default:
    std::memcpy(p, &bits, 8u);
    break;
  }
}

/* Vectors are read and written by component so glm's storage order (e.g. the
   WXYZ quaternion layout) never reaches the wire format. */
void LoadVec(const void *p, JsonFieldType t, f32 (&out)[4]) {
  switch (t) {
  case JsonFieldType::Vec2: {
    const auto &v = *static_cast<const glm::vec2 *>(p);
    out[0] = v.x, out[1] = v.y;
    break;
  }
  case JsonFieldType::Vec3: {
    const auto &v = *static_cast<const glm::vec3 *>(p);
    out[0] = v.x, out[1] = v.y, out[2] = v.z;
    break;
  }
  case JsonFieldType::Vec4: {
    const auto &v = *static_cast<const glm::vec4 *>(p);
    out[0] = v.x, out[1] = v.y, out[2] = v.z, out[3] = v.w;
    break;
  }
  default: {
    const auto &q = *static_cast<const glm::quat *>(p);
    out[0] = q.w, out[1] = q.x, out[2] = q.y, out[3] = q.z;
    break;
  }
  }
}

void StoreVec(void *p, JsonFieldType t, const f32 (&in)[4]) {
  switch (t) {
  case JsonFieldType::Vec2:
    *static_cast<glm::vec2 *>(p) = glm::vec2(in[0], in[1]);
    break;
  case JsonFieldType::Vec3:
    *static_cast<glm::vec3 *>(p) = glm::vec3(in[0], in[1], in[2]);
    break;
  case JsonFieldType::Vec4:
    *static_cast<glm::vec4 *>(p) = glm::vec4(in[0], in[1], in[2], in[3]);
    break;
  default:
    *static_cast<glm::quat *>(p) = glm::quat(in[0], in[1], in[2], in[3]);
    break;
  }
}

bool PutValue(nlohmann::json &slot, const JsonFieldView &f);

bool PutField(nlohmann::json &obj, const JsonFieldView &f) {
  nlohmann::json v;
  if (!f.name || !PutValue(v, f))
    return false;
  obj[f.name] = std::move(v);
  return true;
}

bool PutValue(nlohmann::json &slot, const JsonFieldView &f) {
  const void *ptr = f.ReadPointer();
  if (!ptr)
    return false;
  if (const u32 width = IntWidth(f.type)) {
    if (IntSigned(f.type))
      slot = LoadSigned(ptr, width);
    else
      slot = LoadUnsigned(ptr, width);
    return true;
  }
  if (const u32 dims = VecDims(f.type)) {
    f32 comps[4] = {};
    f32 defaults[4] = {};
    LoadVec(ptr, f.type, comps);
    if (f.default_ptr)
      LoadVec(f.default_ptr, f.type, defaults);
    slot = nlohmann::json::array();
    for (u32 i = 0; i < dims; ++i)
      slot.push_back(std::isfinite(comps[i]) ? comps[i] : defaults[i]);
    return true;
  }
  switch (f.type) {
  case JsonFieldType::F32:
    slot = FiniteOr(*static_cast<const f32 *>(ptr), f.default_ptr);
    break;
  case JsonFieldType::F64:
    slot = FiniteOr(*static_cast<const f64 *>(ptr), f.default_ptr);
    break;
  case JsonFieldType::Bool:
    slot = *static_cast<const bool *>(ptr);
    break;
  case JsonFieldType::String:
    slot = *static_cast<const std::string *>(ptr);
    break;
  case JsonFieldType::Array: {
    if (!f.array_ops || !f.array_ops->size ||
        (!f.array_ops->read_element_fields && (!f.ptr || !f.array_ops->element_fields)))
      return false;
    slot = nlohmann::json::array();
    const u64 n = f.array_ops->size(ptr);
    std::vector<JsonFieldView> elem;
    for (u64 i = 0; i < n; ++i) {
      elem.clear();
      if (f.array_ops->read_element_fields)
        f.array_ops->read_element_fields(ptr, i, elem);
      else
        f.array_ops->element_fields(f.ptr, i, elem);
      nlohmann::json v;
      if (elem.size() == 1 && elem[0].name == nullptr) {
        if (!PutValue(v, elem[0]))
          return false;
      } else {
        v = nlohmann::json::object();
        for (const JsonFieldView &e : elem)
          if (!PutField(v, e))
            return false;
      }
      slot.push_back(std::move(v));
    }
    break;
  }
  case JsonFieldType::Object: {
    slot = nlohmann::json::object();
    std::vector<JsonFieldView> sub;
    if (f.read_object_fields)
      f.read_object_fields(ptr, sub);
    else {
      if (!f.ptr || !f.object_fields)
        return false;
      f.object_fields(f.ptr, sub);
    }
    for (const JsonFieldView &e : sub)
      if (!PutField(slot, e))
        return false;
    break;
  }
  case JsonFieldType::Text: {
    std::string text;
    if (!f.text_ops || !f.text_ops->write(ptr, text))
      return false;
    slot = std::move(text);
    break;
  }
  default:
    return false;
  }
  return true;
}

bool ValidIntSlot(const nlohmann::json &slot, JsonFieldType t) {
  const u32 width = IntWidth(t);
  if (IntSigned(t)) {
    const i64 lo = width == 8u ? std::numeric_limits<i64>::min() : -(i64{1} << (width * 8u - 1u));
    const i64 hi =
        width == 8u ? std::numeric_limits<i64>::max() : (i64{1} << (width * 8u - 1u)) - 1;
    if (slot.is_number_unsigned())
      return slot.get<u64>() <= static_cast<u64>(hi);
    if (slot.is_number_integer()) {
      const i64 v = slot.get<i64>();
      return v >= lo && v <= hi;
    }
    return false;
  }
  const u64 hi = width == 8u ? std::numeric_limits<u64>::max() : (u64{1} << (width * 8u)) - 1u;
  if (slot.is_number_unsigned())
    return slot.get<u64>() <= hi;
  if (slot.is_number_integer()) {
    const i64 v = slot.get<i64>();
    return v >= 0 && static_cast<u64>(v) <= hi;
  }
  return false;
}

bool ValidF32Slot(const nlohmann::json &slot) {
  return slot.is_number() && std::abs(slot.get<double>()) <= std::numeric_limits<f32>::max();
}

/* On failure `where` receives the path of the offending value relative to
   `slot` (".field", "[index]"), for error messages. */
bool ValidateValue(const nlohmann::json &slot, const JsonFieldView &f, std::string &where);

bool ValidateField(const nlohmann::json &obj, const JsonFieldView &f, std::string &where) {
  const auto it = obj.find(f.name);
  if (it == obj.end())
    return true;
  if (ValidateValue(*it, f, where))
    return true;
  where = "." + std::string(f.name) + where;
  return false;
}

bool ValidateValue(const nlohmann::json &slot, const JsonFieldView &f, std::string &where) {
  if (!f.ptr)
    return true;
  if (IntWidth(f.type))
    return ValidIntSlot(slot, f.type);
  if (const u32 dims = VecDims(f.type)) {
    if (!slot.is_array() || slot.size() != dims)
      return false;
    for (const nlohmann::json &c : slot)
      if (!ValidF32Slot(c))
        return false;
    return true;
  }
  switch (f.type) {
  case JsonFieldType::F32:
    return ValidF32Slot(slot);
  case JsonFieldType::F64:
    return slot.is_number() && std::isfinite(slot.get<double>());
  case JsonFieldType::Bool:
    return slot.is_boolean();
  case JsonFieldType::String:
    return slot.is_string();
  case JsonFieldType::Text:
    return f.text_ops && slot.is_string() &&
           f.text_ops->read(slot.get_ref<const std::string &>(), nullptr);
  case JsonFieldType::Array: {
    if (!slot.is_array())
      return false;
    const auto &arr = slot.get_ref<const nlohmann::json::array_t &>();
    if (!f.array_ops || !f.array_ops->resize || !f.array_ops->size || !f.array_ops->element_fields)
      return false;
    if (arr.empty())
      return true;
    /* Inspect element schema without corrupting caller elements: if the vector
       is currently empty, temporarily allocate one prototype element and
       restore it to empty before returning. */
    const u64 orig_size = f.array_ops->size(f.ptr);
    const bool grew_temp = (orig_size == 0u);
    if (grew_temp)
      f.array_ops->resize(f.ptr, 1u);
    std::vector<JsonFieldView> schema;
    f.array_ops->element_fields(f.ptr, 0u, schema);
    bool ok = true;
    for (u64 i = 0; ok && i < arr.size(); ++i) {
      const nlohmann::json &item = arr[i];
      if (schema.size() == 1u && schema[0].name == nullptr) {
        ok = ValidateValue(item, schema[0], where);
      } else {
        ok = item.is_object();
        for (u64 k = 0; ok && k < schema.size(); ++k)
          ok = ValidateField(item, schema[k], where);
      }
      if (!ok)
        where = "[" + std::to_string(i) + "]" + where;
    }
    if (grew_temp)
      f.array_ops->resize(f.ptr, 0u);
    return ok;
  }
  case JsonFieldType::Object: {
    if (!slot.is_object())
      return false;
    if (!f.object_fields)
      return true;
    std::vector<JsonFieldView> sub;
    f.object_fields(f.ptr, sub);
    for (const JsonFieldView &e : sub) {
      if (!ValidateField(slot, e, where))
        return false;
    }
    return true;
  }
  default:
    return false;
  }
}

bool GetValueUnchecked(const nlohmann::json &slot, const JsonFieldView &f);

/* Applies a pre-validated JSON object field without re-running ValidateValue,
   preventing exponential O(2^D) re-validation on nested schemas. */
bool GetFieldUnchecked(const nlohmann::json &obj, const JsonFieldView &f) {
  const auto it = obj.find(f.name);
  if (it == obj.end())
    return true;
  return GetValueUnchecked(*it, f);
}

bool GetValueUnchecked(const nlohmann::json &slot, const JsonFieldView &f) {
  if (!f.ptr)
    return true;
  if (const u32 width = IntWidth(f.type)) {
    const u64 bits =
        slot.is_number_unsigned() ? slot.get<u64>() : static_cast<u64>(slot.get<i64>());
    StoreInt(f.ptr, width, bits);
    return true;
  }
  if (const u32 dims = VecDims(f.type)) {
    f32 comps[4] = {};
    for (u32 i = 0; i < dims; ++i)
      comps[i] = slot[i].get<f32>();
    StoreVec(f.ptr, f.type, comps);
    return true;
  }
  switch (f.type) {
  case JsonFieldType::F32:
    *static_cast<f32 *>(f.ptr) = slot.get<f32>();
    return true;
  case JsonFieldType::F64:
    *static_cast<f64 *>(f.ptr) = slot.get<f64>();
    return true;
  case JsonFieldType::Bool:
    *static_cast<bool *>(f.ptr) = slot.get<bool>();
    return true;
  case JsonFieldType::String:
    *static_cast<std::string *>(f.ptr) = slot.get_ref<const std::string &>();
    return true;
  case JsonFieldType::Text:
    return f.text_ops->read(slot.get_ref<const std::string &>(), f.ptr);
  case JsonFieldType::Array: {
    const auto &arr = slot.get_ref<const nlohmann::json::array_t &>();
    f.array_ops->resize(f.ptr, arr.size());
    std::vector<JsonFieldView> elem;
    for (u64 i = 0; i < arr.size(); ++i) {
      elem.clear();
      f.array_ops->element_fields(f.ptr, i, elem);
      if (elem.size() == 1 && elem[0].name == nullptr) {
        if (!GetValueUnchecked(arr[i], elem[0]))
          return false;
      } else {
        for (const JsonFieldView &e : elem)
          if (!GetFieldUnchecked(arr[i], e))
            return false;
      }
    }
    return true;
  }
  case JsonFieldType::Object: {
    if (!f.object_fields)
      return true;
    std::vector<JsonFieldView> sub;
    f.object_fields(f.ptr, sub);
    for (const JsonFieldView &e : sub)
      if (!GetFieldUnchecked(slot, e))
        return false;
    return true;
  }
  default:
    return false;
  }
}

Error TypeMismatch(std::string_view origin, std::string_view where) {
  return Error(ErrorCategory::ParseFailure,
               "type mismatch in '" + std::string(origin) + std::string(where) + "'");
}

/* Validate-all-then-apply over one JSON object. */
VoidResult ApplyObject(std::span<const JsonFieldView> fields, const nlohmann::json &j,
                       std::string_view origin) {
  if (!j.is_object())
    return std::unexpected(
        Error(ErrorCategory::ParseFailure, "'" + std::string(origin) + "' expects a JSON object"));
  for (const JsonFieldView &f : fields) {
    std::string where;
    if (!ValidateField(j, f, where))
      return std::unexpected(TypeMismatch(origin, where));
  }
  for (const JsonFieldView &f : fields)
    if (!GetFieldUnchecked(j, f))
      return std::unexpected(TypeMismatch(origin, {}));
  return {};
}

VoidResult ParseAndGet(std::span<const JsonFieldView> fields, std::string_view text,
                       std::string_view origin) {
  const nlohmann::json j = mosaic::detail::ParseBoundedJson(text);
  if (j.is_discarded()) {
    return std::unexpected(
        Error(ErrorCategory::ParseFailure, "malformed '" + std::string(origin) + "'"));
  }
  return ApplyObject(fields, j, origin);
}

} /* namespace */

bool AllFieldsSupported(std::span<const JsonFieldView> fields) {
  std::vector<JsonFieldView> nested;
  for (const JsonFieldView &f : fields) {
    nested.clear();
    if (f.type == JsonFieldType::Unsupported)
      return false;
    if (f.type == JsonFieldType::Object) {
      if (f.ptr == nullptr)
        return false;
      f.object_fields(f.ptr, nested);
    } else if (f.type == JsonFieldType::Array) {
      if (f.ptr == nullptr)
        return false;
      f.array_ops->resize(f.ptr, 1u);
      f.array_ops->element_fields(f.ptr, 0u, nested);
    }
    if (!AllFieldsSupported(nested))
      return false;
  }
  return true;
}

Result<JsonValue> WriteJsonObject(std::span<const JsonFieldView> fields) {
  nlohmann::json j = nlohmann::json::object();
  for (const JsonFieldView &f : fields)
    if (!PutField(j, f))
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument,
                "Field '" + std::string(f.name ? f.name : "") + "' has no JSON representation"});
  return JsonAccess::Adopt(std::move(j));
}

VoidResult ReadJsonObject(std::span<const JsonFieldView> fields, JsonView object,
                          std::string_view origin) {
  return ApplyObject(fields, JsonAccess::Raw(object), origin);
}

VoidResult SaveJsonFields(std::span<const JsonFieldView> fields, PathArg path) {
  Result<JsonValue> j = WriteJsonObject(fields);
  if (!j)
    return std::unexpected(std::move(j.error()));
  std::string text = j->Dump(2);
  text += '\n';
  return platform::fs::WriteFileAtomic(std::move(path), std::as_bytes(std::span{text}));
}

VoidResult LoadJsonFields(std::span<const JsonFieldView> fields, PathArg path) {
  std::string text;
  if (VoidResult r = platform::fs::ReadTextFile(path, &text); !r) {
    return std::unexpected(r.error());
  }
  return ParseAndGet(fields, text, path.Utf8());
}

VoidResult LoadJsonFieldsFromText(std::span<const JsonFieldView> fields, std::string_view text,
                                  std::string_view origin) {
  return ParseAndGet(fields, text, origin);
}

VoidResult LoadJsonRootArray(const JsonFieldView &array_view, std::string_view text,
                             std::string_view origin) {
  const nlohmann::json j = mosaic::detail::ParseBoundedJson(text);
  if (j.is_discarded() || !j.is_array()) {
    return std::unexpected(
        Error(ErrorCategory::ParseFailure, "malformed '" + std::string(origin) + "'"));
  }
  std::string where;
  if (!ValidateValue(j, array_view, where) || !GetValueUnchecked(j, array_view)) {
    return std::unexpected(TypeMismatch(origin, where));
  }
  return {};
}

namespace {

template <typename MapT>
VoidResult LoadJsonStringMapImpl(MapT &out, std::string_view text, std::string_view origin) {
  const nlohmann::json j = mosaic::detail::ParseBoundedJson(text);
  if (j.is_discarded() || !j.is_object()) {
    return std::unexpected(
        Error(ErrorCategory::ParseFailure, "'" + std::string(origin) + "' is not a flat object"));
  }
  out.clear();
  for (const auto &[key, value] : j.items())
    if (value.is_string())
      out.emplace(key, value.get_ref<const std::string &>());
  return {};
}

} /* namespace */

VoidResult LoadJsonStringMap(std::unordered_map<std::string, std::string> &out,
                             std::string_view text, std::string_view origin) {
  return LoadJsonStringMapImpl(out, text, origin);
}

VoidResult LoadJsonStringMap(mosaic::base::StringMap<std::string> &out, std::string_view text,
                             std::string_view origin) {
  return LoadJsonStringMapImpl(out, text, origin);
}

} /* namespace mosaic::core */