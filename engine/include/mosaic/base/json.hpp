#pragma once

// Opaque JSON DOM: the only JSON tree type in public headers. Storage lives
// behind a PIMPL so no third-party parser templates leak into SDK headers.
// All operations are -fno-exceptions and -fno-rtti safe.

#include <concepts>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>

namespace mosaic {

namespace detail {
struct JsonAccess;
} // namespace detail

enum class JsonKind : u8 { Null, Bool, Int, UInt, Float, String, Array, Object };

class JsonValue;

/// Non-owning, read-only view of one JSON node. A default-constructed view is JSON null. A view
/// stays valid only while the JsonValue it came from is alive and unmodified; any mutation of the
/// owner invalidates every view into it.
class JsonView {
public:
  JsonView() noexcept = default;

  [[nodiscard]] MOSAIC_CORE_API JsonKind Kind() const noexcept;
  [[nodiscard]] bool IsNull() const noexcept { return Kind() == JsonKind::Null; }
  [[nodiscard]] bool IsBool() const noexcept { return Kind() == JsonKind::Bool; }
  [[nodiscard]] bool IsString() const noexcept { return Kind() == JsonKind::String; }
  [[nodiscard]] bool IsArray() const noexcept { return Kind() == JsonKind::Array; }
  [[nodiscard]] bool IsObject() const noexcept { return Kind() == JsonKind::Object; }
  [[nodiscard]] bool IsInteger() const noexcept {
    return Kind() == JsonKind::Int || Kind() == JsonKind::UInt;
  }
  [[nodiscard]] bool IsNumber() const noexcept { return IsInteger() || Kind() == JsonKind::Float; }

  /// Element count of an array or object; 0 for every other kind.
  [[nodiscard]] MOSAIC_CORE_API u64 Size() const noexcept;
  /// Array element `index`; a null view when out of range or not an array.
  [[nodiscard]] MOSAIC_CORE_API JsonView At(u64 index) const noexcept;
  /// Object member `key`; nullopt when absent or not an object.
  [[nodiscard]] MOSAIC_CORE_API std::optional<JsonView> Find(std::string_view key) const noexcept;
  [[nodiscard]] bool Contains(std::string_view key) const noexcept { return Find(key).has_value(); }

  /// Typed reads fail with ParseFailure on a kind mismatch or when the stored integer does not fit
  /// the requested type. AsF64 accepts any number.
  [[nodiscard]] MOSAIC_CORE_API Result<bool> AsBool() const;
  [[nodiscard]] MOSAIC_CORE_API Result<i64> AsI64() const;
  [[nodiscard]] MOSAIC_CORE_API Result<u64> AsU64() const;
  [[nodiscard]] MOSAIC_CORE_API Result<f64> AsF64() const;
  /// The returned view aliases the node's storage (same lifetime as this view).
  [[nodiscard]] MOSAIC_CORE_API Result<std::string_view> AsString() const;

  /// Visits object members in key order as fn(std::string_view key, JsonView value); does nothing
  /// for non-objects.
  template <typename Fn> void ForEachMember(Fn fn) const {
    ForEachMemberRaw(&MemberThunk<Fn>, &fn);
  }

  [[nodiscard]] MOSAIC_CORE_API JsonValue Clone() const;
  /// indent < 0 emits compact JSON; invalid UTF-8 is replaced, never fatal.
  [[nodiscard]] MOSAIC_CORE_API std::string Dump(i32 indent = -1) const;
  [[nodiscard]] MOSAIC_CORE_API bool operator==(const JsonView &other) const noexcept;

private:
  using MemberFn = void (*)(void *ctx, std::string_view key, JsonView value);

  template <typename Fn> static void MemberThunk(void *ctx, std::string_view key, JsonView value) {
    (*static_cast<Fn *>(ctx))(key, value);
  }

  MOSAIC_CORE_API void ForEachMemberRaw(MemberFn fn, void *ctx) const;

  explicit JsonView(const void *node) noexcept : node_(node) {}

  const void *node_ = nullptr;

  friend class JsonValue;
  friend struct detail::JsonAccess;
};

/// Owning JSON node. Copies are deep; a default-constructed or moved-from value is JSON null.
class JsonValue {
public:
  MOSAIC_CORE_API JsonValue() noexcept;
  MOSAIC_CORE_API ~JsonValue();
  MOSAIC_CORE_API JsonValue(const JsonValue &other);
  MOSAIC_CORE_API JsonValue &operator=(const JsonValue &other);
  MOSAIC_CORE_API JsonValue(JsonValue &&other) noexcept;
  MOSAIC_CORE_API JsonValue &operator=(JsonValue &&other) noexcept;

  MOSAIC_CORE_API explicit JsonValue(bool value);
  MOSAIC_CORE_API explicit JsonValue(i64 value);
  MOSAIC_CORE_API explicit JsonValue(u64 value);
  MOSAIC_CORE_API explicit JsonValue(f64 value);
  MOSAIC_CORE_API explicit JsonValue(std::string_view value);
  explicit JsonValue(const char *value)
      : JsonValue(value != nullptr ? std::string_view(value) : std::string_view{}) {}
  explicit JsonValue(f32 value) : JsonValue(static_cast<f64>(value)) {}
  template <std::integral T>
    requires(!std::same_as<T, bool> && !std::same_as<T, i64> && !std::same_as<T, u64>)
  explicit JsonValue(T value)
      : JsonValue(static_cast<std::conditional_t<std::is_signed_v<T>, i64, u64>>(value)) {}

  [[nodiscard]] static JsonValue Null() noexcept { return JsonValue{}; }
  [[nodiscard]] MOSAIC_CORE_API static JsonValue Object();
  [[nodiscard]] MOSAIC_CORE_API static JsonValue Array();

  /// Fails with ParseFailure on malformed input or past the limits (64 MiB of text, 128 levels of
  /// nesting, 1,000,000 nodes); never aborts.
  [[nodiscard]] MOSAIC_CORE_API static Result<JsonValue> Parse(std::string_view text);

  [[nodiscard]] MOSAIC_CORE_API JsonView View() const noexcept;

  [[nodiscard]] JsonKind Kind() const noexcept { return View().Kind(); }
  [[nodiscard]] bool IsNull() const noexcept { return View().IsNull(); }
  [[nodiscard]] bool IsObject() const noexcept { return View().IsObject(); }
  [[nodiscard]] bool IsArray() const noexcept { return View().IsArray(); }
  [[nodiscard]] u64 Size() const noexcept { return View().Size(); }
  [[nodiscard]] JsonView At(u64 index) const noexcept { return View().At(index); }
  [[nodiscard]] std::optional<JsonView> Find(std::string_view key) const noexcept {
    return View().Find(key);
  }
  [[nodiscard]] bool Contains(std::string_view key) const noexcept { return View().Contains(key); }
  [[nodiscard]] std::string Dump(i32 indent = -1) const { return View().Dump(indent); }

  /// Set inserts or replaces a member; a null value becomes an empty object first. Push appends; a
  /// null value becomes an empty array first. Both fail with InvalidArgument on any other kind.
  [[nodiscard]] MOSAIC_CORE_API VoidResult Set(std::string_view key, JsonValue value);
  [[nodiscard]] MOSAIC_CORE_API VoidResult Push(JsonValue value);
  /// Removes member `key`; false when absent or not an object.
  MOSAIC_CORE_API bool Erase(std::string_view key);
  /// Moves member `key` out and removes it; nullopt when absent.
  [[nodiscard]] MOSAIC_CORE_API std::optional<JsonValue> Take(std::string_view key);
  /// Applies an RFC 7396 JSON Merge Patch in place.
  MOSAIC_CORE_API void MergePatch(JsonView patch);

  [[nodiscard]] bool operator==(const JsonValue &other) const noexcept {
    return View() == other.View();
  }

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;

  friend struct detail::JsonAccess;
};

} // namespace mosaic
