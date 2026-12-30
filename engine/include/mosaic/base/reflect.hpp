#pragma once

// Header-only reflection for components and enums. A component lists its fields
// ONCE with MOSAIC_REFLECT_COMPONENT (misspelled fields fail to compile); ForEachField
// then visits each by name and reference. MOSAIC_REFLECT_ENUM registers value<->name
// pairs for inspector dropdowns and name-based serialization. Zero cost unless
// used. Lives in base (its only dependency) so every layer - core included -
// can reflect its own types.

#include <concepts>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <mosaic/base/defines.hpp>

namespace mosaic {

template <typename T> struct Reflect; // Specialised per type via MOSAIC_REFLECT_BEGIN/END below.

/// What a field holds where its type does not say, set with MOSAIC_REFLECT_FIELD_AS or
/// MOSAIC_REFLECT_FIELD_META so that nothing guesses from the field's name.
enum class FieldHint : u8 {
  None,
  Path,  ///< A string holding a file path. Serializers store it as a plain string.
  Color, ///< Linear RGB or RGBA in a vector, or RGBA packed into a u32.
  Angle, ///< Radians, which a tool shows as degrees.
};

/// Describes a field to a tool that builds an editor for it. The engine does not enforce any of it,
/// and serializers ignore everything but the hint. The strings are literals of the module that
/// reflects the type.
struct FieldMeta {
  FieldHint hint = FieldHint::None;
  std::string_view label{}; ///< Shown instead of the field's name; empty means the name.
  std::string_view tooltip{};
  std::string_view unit{}; ///< Of the stored value, such as "m" or "kg".
  /// Of a field that names a file: "mesh", "material", "texture", "sound", "font", "animgraph" or
  /// a word of the application's own; empty where any file will do.
  std::string_view asset{};
  /// Useful range of each component, in stored units; infinite where there is no bound.
  f64 min = -std::numeric_limits<f64>::infinity();
  f64 max = std::numeric_limits<f64>::infinity();
  f64 step = 0.0; ///< Increment for dragging and arrow keys; 0 leaves it to the tool.

  /// Lets a ForEachField visitor take a FieldHint when it needs nothing else.
  constexpr operator FieldHint() const noexcept { return hint; }
};

/// std::vector detection + "has a Reflect<> specialisation" - shared by every reflection consumer
/// (binary codec, JsonView, component registry).
template <typename> struct VecElem {
  static constexpr bool is = false;
};
template <typename E, typename A> struct VecElem<std::vector<E, A>> {
  static constexpr bool is = true;
  using type = E;
};

template <typename T> inline constexpr bool kHasReflect = requires { Reflect<T>::name; };

} // namespace mosaic

#define MOSAIC_REFLECT_BEGIN(T)                                                                    \
  namespace mosaic {                                                                               \
  template <> struct Reflect<T> {                                                                  \
    using Type = T;                                                                                \
    /* maybe_unused: a TU-local REFLECT'd struct (internal                                         \
       linkage) trips -Wunused-const-variable otherwise. */                                        \
    [[maybe_unused]] static constexpr const char *name = #T;                                       \
    template <typename Self, typename Fn>                                                          \
      requires std::same_as<std::remove_cvref_t<Self>, T>                                          \
    static void ForEachField(Self &&v, Fn &&fn) {
#define MOSAIC_REFLECT_FIELD(field) fn(#field, v.field, ::mosaic::FieldMeta{});
#define MOSAIC_REFLECT_FIELD_AS(field, field_hint)                                                 \
  fn(#field, v.field, ::mosaic::FieldMeta{.hint = ::mosaic::FieldHint::field_hint});
/// MOSAIC_REFLECT_FIELD_META(fov, .hint = FieldHint::Angle, .min = 0.1, .max = 3.0) with any
/// members of FieldMeta, in their order.
#define MOSAIC_REFLECT_FIELD_META(field, ...) fn(#field, v.field, ::mosaic::FieldMeta{__VA_ARGS__});

#define MOSAIC_REFLECT_END()                                                                       \
  }                                                                                                \
  }                                                                                                \
  ;                                                                                                \
  }

/// Variadic FOR_EACH (C++20 __VA_OPT__): MOSAIC_FOR_EACH(M, a, b, c) -> M(a) M(b) M(c). The EXPAND
/// ladder allows up to 4^5 = 1024 list items before another recursion pass would be needed - far
/// more than any component has.
#define MOSAIC_PE_EXPAND(...)                                                                      \
  MOSAIC_PE_EXPAND4(MOSAIC_PE_EXPAND4(MOSAIC_PE_EXPAND4(MOSAIC_PE_EXPAND4(__VA_ARGS__))))
#define MOSAIC_PE_EXPAND4(...)                                                                     \
  MOSAIC_PE_EXPAND3(MOSAIC_PE_EXPAND3(MOSAIC_PE_EXPAND3(MOSAIC_PE_EXPAND3(__VA_ARGS__))))
#define MOSAIC_PE_EXPAND3(...)                                                                     \
  MOSAIC_PE_EXPAND2(MOSAIC_PE_EXPAND2(MOSAIC_PE_EXPAND2(MOSAIC_PE_EXPAND2(__VA_ARGS__))))
#define MOSAIC_PE_EXPAND2(...)                                                                     \
  MOSAIC_PE_EXPAND1(MOSAIC_PE_EXPAND1(MOSAIC_PE_EXPAND1(MOSAIC_PE_EXPAND1(__VA_ARGS__))))
#define MOSAIC_PE_EXPAND1(...) __VA_ARGS__

#define MOSAIC_PE_PARENS ()

#define MOSAIC_FOR_EACH(macro, ...)                                                                \
  __VA_OPT__(MOSAIC_PE_EXPAND(MOSAIC_FOR_EACH_HELPER(macro, __VA_ARGS__)))
#define MOSAIC_FOR_EACH_HELPER(macro, a1, ...)                                                     \
  macro(a1) __VA_OPT__(MOSAIC_FOR_EACH_AGAIN MOSAIC_PE_PARENS(macro, __VA_ARGS__))
#define MOSAIC_FOR_EACH_AGAIN() MOSAIC_FOR_EACH_HELPER

/// Emit one MOSAIC_REFLECT_FIELD per listed field name.
#define MOSAIC_COMPONENT_REFLECT_FIELD(field) MOSAIC_REFLECT_FIELD(field)

/// MOSAIC_REFLECT_COMPONENT(QualifiedType, field1, field2, ...) -> full Reflect<T> specialisation.
#define MOSAIC_REFLECT_COMPONENT(QualifiedType, ...)                                               \
  MOSAIC_REFLECT_BEGIN(QualifiedType)                                                              \
  MOSAIC_FOR_EACH(MOSAIC_COMPONENT_REFLECT_FIELD, __VA_ARGS__)                                     \
  MOSAIC_REFLECT_END()

// Enum reflection. Lookups are by value/name, so they don't care about
// declaration order.

namespace mosaic {

template <typename E> struct EnumEntry {
  const char *name;
  E value;
};

/// Primary template: an enum with no MOSAIC_REFLECT_ENUM is simply "not reflected".
template <typename E> struct EnumReflect {
  static constexpr bool reflected = false;
};

/// Name for a value, or "" if E isn't reflected / the value has no entry.
template <typename E> [[nodiscard]] inline const char *EnumName(E value) noexcept {
  if constexpr (EnumReflect<E>::reflected)
    for (const EnumEntry<E> &e : EnumReflect<E>::Entries())
      if (e.value == value)
        return e.name;
  return "";
}

/// Value for a name; returns false (out untouched) if unknown or E isn't reflected.
template <typename E> [[nodiscard]] inline bool EnumValue(std::string_view name, E &out) noexcept {
  if constexpr (EnumReflect<E>::reflected)
    for (const EnumEntry<E> &e : EnumReflect<E>::Entries())
      if (name == e.name) {
        out = e.value;
        return true;
      }
  return false;
}

/// Values that JSON stores as one string. Every MOSAIC_REFLECT_ENUM'd enum qualifies and is stored
/// by enumerator name; specialise for other types. Write returns false for a value with no text
/// form, Read for text it does not recognise.
template <typename T> struct TextCodec {
  static constexpr bool enabled = EnumReflect<T>::reflected;
  [[nodiscard]] static bool Write(const T &value, std::string &out) {
    out = EnumName(value);
    return !out.empty();
  }
  [[nodiscard]] static bool Read(std::string_view text, T &out) { return EnumValue(text, out); }
};

} // namespace mosaic

#define MOSAIC_ENUM_ENTRY(x) ::mosaic::EnumEntry<EnumReflectType>{#x, EnumReflectType::x},

/// MOSAIC_REFLECT_ENUM(Type, Val1, Val2, ...) at global scope - needs at least one value.
#define MOSAIC_REFLECT_ENUM(E, ...)                                                                \
  namespace mosaic {                                                                               \
  template <> struct EnumReflect<E> {                                                              \
    using EnumReflectType = E;                                                                     \
    static constexpr bool reflected = true;                                                        \
    static std::span<const ::mosaic::EnumEntry<E>> Entries() noexcept {                            \
      static constexpr ::mosaic::EnumEntry<E> kEntries[] = {                                       \
          MOSAIC_FOR_EACH(MOSAIC_ENUM_ENTRY, __VA_ARGS__)};                                        \
      return {kEntries, sizeof(kEntries) / sizeof(kEntries[0])};                                   \
    }                                                                                              \
  };                                                                                               \
  }

/// The names without the prefix, for one more release. Define MOSAIC_NO_UNPREFIXED_MACROS to leave
/// them out, for example when another library has macros of the same name.
#ifndef MOSAIC_NO_UNPREFIXED_MACROS
#define REFLECT_BEGIN MOSAIC_REFLECT_BEGIN
#define REFLECT_FIELD MOSAIC_REFLECT_FIELD
#define REFLECT_FIELD_AS MOSAIC_REFLECT_FIELD_AS
#define REFLECT_FIELD_META MOSAIC_REFLECT_FIELD_META
#define REFLECT_END MOSAIC_REFLECT_END
#define REFLECT_COMPONENT MOSAIC_REFLECT_COMPONENT
#define REFLECT_ENUM MOSAIC_REFLECT_ENUM
#ifdef __clang__
#pragma clang deprecated(REFLECT_BEGIN, "use MOSAIC_REFLECT_BEGIN")
#pragma clang deprecated(REFLECT_FIELD, "use MOSAIC_REFLECT_FIELD")
#pragma clang deprecated(REFLECT_FIELD_AS, "use MOSAIC_REFLECT_FIELD_AS")
#pragma clang deprecated(REFLECT_FIELD_META, "use MOSAIC_REFLECT_FIELD_META")
#pragma clang deprecated(REFLECT_END, "use MOSAIC_REFLECT_END")
#pragma clang deprecated(REFLECT_COMPONENT, "use MOSAIC_REFLECT_COMPONENT")
#pragma clang deprecated(REFLECT_ENUM, "use MOSAIC_REFLECT_ENUM")
#endif
#endif
