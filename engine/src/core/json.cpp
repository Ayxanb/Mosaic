#include <mosaic/base/json.hpp>

#include <limits>
#include <utility>

#include <mosaic_internal/bounded_json.hpp>
#include <mosaic_internal/json_access.hpp>

namespace mosaic {

using detail::JsonAccess;

namespace {

Error KindMismatch(std::string_view expected) {
  return Error{ErrorCategory::ParseFailure, "JSON value is not " + std::string(expected)};
}

} /* namespace */

/* ---- JsonView ---- */

JsonKind JsonView::Kind() const noexcept {
  switch (JsonAccess::Raw(*this).type()) {
  case nlohmann::json::value_t::boolean:
    return JsonKind::Bool;
  case nlohmann::json::value_t::number_integer:
    return JsonKind::Int;
  case nlohmann::json::value_t::number_unsigned:
    return JsonKind::UInt;
  case nlohmann::json::value_t::number_float:
    return JsonKind::Float;
  case nlohmann::json::value_t::string:
    return JsonKind::String;
  case nlohmann::json::value_t::array:
    return JsonKind::Array;
  case nlohmann::json::value_t::object:
    return JsonKind::Object;
  default:
    return JsonKind::Null;
  }
}

u64 JsonView::Size() const noexcept {
  const nlohmann::json &j = JsonAccess::Raw(*this);
  return (j.is_array() || j.is_object()) ? static_cast<u64>(j.size()) : 0u;
}

JsonView JsonView::At(u64 index) const noexcept {
  const nlohmann::json &j = JsonAccess::Raw(*this);
  if (!j.is_array() || index >= j.size())
    return JsonView{};
  return JsonView(&j[static_cast<std::size_t>(index)]);
}

std::optional<JsonView> JsonView::Find(std::string_view key) const noexcept {
  const nlohmann::json &j = JsonAccess::Raw(*this);
  if (!j.is_object())
    return std::nullopt;
  const auto it = j.find(key);
  if (it == j.end())
    return std::nullopt;
  return JsonView(&*it);
}

Result<bool> JsonView::AsBool() const {
  const nlohmann::json &j = JsonAccess::Raw(*this);
  if (!j.is_boolean())
    return std::unexpected(KindMismatch("a boolean"));
  return j.get<bool>();
}

Result<i64> JsonView::AsI64() const {
  const nlohmann::json &j = JsonAccess::Raw(*this);
  if (j.is_number_unsigned()) {
    const u64 raw = j.get<u64>();
    if (raw > static_cast<u64>(std::numeric_limits<i64>::max()))
      return std::unexpected(
          Error{ErrorCategory::ParseFailure, "JSON integer exceeds signed 64-bit range"});
    return static_cast<i64>(raw);
  }
  if (j.is_number_integer())
    return j.get<i64>();
  return std::unexpected(KindMismatch("an integer"));
}

Result<u64> JsonView::AsU64() const {
  const nlohmann::json &j = JsonAccess::Raw(*this);
  if (j.is_number_unsigned())
    return j.get<u64>();
  if (j.is_number_integer()) {
    const i64 raw = j.get<i64>();
    if (raw < 0)
      return std::unexpected(
          Error{ErrorCategory::ParseFailure, "JSON integer must be non-negative"});
    return static_cast<u64>(raw);
  }
  return std::unexpected(KindMismatch("an integer"));
}

Result<f64> JsonView::AsF64() const {
  const nlohmann::json &j = JsonAccess::Raw(*this);
  if (!j.is_number())
    return std::unexpected(KindMismatch("a number"));
  return j.get<f64>();
}

Result<std::string_view> JsonView::AsString() const {
  const nlohmann::json &j = JsonAccess::Raw(*this);
  if (!j.is_string())
    return std::unexpected(KindMismatch("a string"));
  return std::string_view(j.get_ref<const std::string &>());
}

void JsonView::ForEachMemberRaw(MemberFn fn, void *ctx) const {
  const nlohmann::json &j = JsonAccess::Raw(*this);
  if (!j.is_object())
    return;
  for (auto it = j.begin(); it != j.end(); ++it)
    fn(ctx, it.key(), JsonView(&*it));
}

JsonValue JsonView::Clone() const {
  if (!node_)
    return JsonValue{};
  return JsonAccess::Adopt(nlohmann::json(JsonAccess::Raw(*this)));
}

std::string JsonView::Dump(i32 indent) const {
  return JsonAccess::Raw(*this).dump(indent, ' ', false, nlohmann::json::error_handler_t::replace);
}

bool JsonView::operator==(const JsonView &other) const noexcept {
  return JsonAccess::Raw(*this) == JsonAccess::Raw(other);
}

/* ---- JsonValue ---- */

JsonValue::JsonValue() noexcept = default;
JsonValue::~JsonValue() = default;

JsonValue::JsonValue(const JsonValue &other) {
  if (other.impl_)
    impl_ = std::make_unique<Impl>(*other.impl_);
}

JsonValue &JsonValue::operator=(const JsonValue &other) {
  if (this != &other)
    impl_ = other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr;
  return *this;
}

JsonValue::JsonValue(JsonValue &&other) noexcept = default;
JsonValue &JsonValue::operator=(JsonValue &&other) noexcept = default;

JsonValue::JsonValue(bool value) : impl_(std::make_unique<Impl>(Impl{value})) {}
JsonValue::JsonValue(i64 value) : impl_(std::make_unique<Impl>(Impl{value})) {}
JsonValue::JsonValue(u64 value) : impl_(std::make_unique<Impl>(Impl{value})) {}
JsonValue::JsonValue(f64 value) : impl_(std::make_unique<Impl>(Impl{value})) {}
JsonValue::JsonValue(std::string_view value)
    : impl_(std::make_unique<Impl>(Impl{std::string(value)})) {}

JsonValue JsonValue::Object() { return JsonAccess::Adopt(nlohmann::json::object()); }

JsonValue JsonValue::Array() { return JsonAccess::Adopt(nlohmann::json::array()); }

Result<JsonValue> JsonValue::Parse(std::string_view text) {
  nlohmann::json parsed = detail::ParseBoundedJson(text);
  if (parsed.is_discarded())
    return std::unexpected(Error{ErrorCategory::ParseFailure, "invalid or over-limit JSON text"});
  return JsonAccess::Adopt(std::move(parsed));
}

JsonView JsonValue::View() const noexcept { return impl_ ? JsonView(&impl_->value) : JsonView{}; }

VoidResult JsonValue::Set(std::string_view key, JsonValue value) {
  nlohmann::json &j = JsonAccess::Raw(*this);
  if (j.is_null())
    j = nlohmann::json::object();
  if (!j.is_object())
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "JsonValue::Set: value is not an object"});
  j[std::string(key)] = std::move(JsonAccess::Raw(value));
  return {};
}

VoidResult JsonValue::Push(JsonValue value) {
  nlohmann::json &j = JsonAccess::Raw(*this);
  if (j.is_null())
    j = nlohmann::json::array();
  if (!j.is_array())
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "JsonValue::Push: value is not an array"});
  j.push_back(std::move(JsonAccess::Raw(value)));
  return {};
}

bool JsonValue::Erase(std::string_view key) {
  if (!impl_ || !impl_->value.is_object())
    return false;
  const auto it = impl_->value.find(key);
  if (it == impl_->value.end())
    return false;
  impl_->value.erase(it);
  return true;
}

std::optional<JsonValue> JsonValue::Take(std::string_view key) {
  if (!impl_ || !impl_->value.is_object())
    return std::nullopt;
  const auto it = impl_->value.find(key);
  if (it == impl_->value.end())
    return std::nullopt;
  JsonValue out = JsonAccess::Adopt(std::move(*it));
  impl_->value.erase(it);
  return out;
}

void JsonValue::MergePatch(JsonView patch) {
  JsonAccess::Raw(*this).merge_patch(JsonAccess::Raw(patch));
}

} /* namespace mosaic */
