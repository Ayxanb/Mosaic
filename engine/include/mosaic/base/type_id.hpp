#pragma once

#include <cstdint>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/hash.hpp>

namespace mosaic {

namespace detail {

template <typename T> constexpr std::string_view RawTypeName() noexcept {
#if defined(__clang__) || defined(__GNUC__)
  return __PRETTY_FUNCTION__;
#elif defined(_MSC_VER)
  return __FUNCSIG__;
#else
#error "Unsupported compiler for RawTypeName"
#endif
}

/// True when T is, or is built from, a type in an anonymous namespace. The spellings are those of
/// Clang, GCC and MSVC.
template <typename T>
inline constexpr bool kIsPrivateType =
    RawTypeName<T>().find("(anonymous namespace)") != std::string_view::npos ||
    RawTypeName<T>().find("{anonymous}") != std::string_view::npos ||
    RawTypeName<T>().find("`anonymous-namespace'") != std::string_view::npos;

/// Has internal linkage for a private T, so every source file has its own.
template <typename T> struct PrivateTypeAnchor {
  static inline char anchor = 0;
};

} // namespace detail

/// Runtime identity of a type: never persist it. Equal for the same type across modules built with
/// one toolchain. Types of the same name in the anonymous namespaces of two files are different
/// types with different ids, which last only while their module stays loaded. Clang spells a type
/// that is local to a function without its scope, so give such types unique names.
using TypeId = u64;

template <typename T> [[nodiscard]] TypeId TypeIdOf() noexcept {
  constexpr u64 kNameHash = base::Fnv1a64(detail::RawTypeName<T>());
  if constexpr (detail::kIsPrivateType<T>) {
    return base::HashCombine64(
        kNameHash, reinterpret_cast<std::uintptr_t>(&detail::PrivateTypeAnchor<T>::anchor));
  } else {
    return kNameHash;
  }
}

} // namespace mosaic
