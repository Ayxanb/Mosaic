#pragma once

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
  return "mosaic::unknown_type";
#endif
}

} // namespace detail

/// Hash of the compiler's spelling of a type. Equal for the same type across modules built with one
/// toolchain; not stable across compilers, so never persist it.
using TypeId = u64;

template <typename T> constexpr TypeId TypeIdOf() noexcept {
  return ::mosaic::base::Fnv1a64(detail::RawTypeName<T>());
}

} // namespace mosaic
