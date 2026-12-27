#pragma once

#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/modules/semver.hpp>

namespace mosaic {

namespace detail {

constexpr u64 FnvMixByte(u64 h, u8 b) noexcept {
  h ^= static_cast<u64>(b);
  return h * ::mosaic::base::kFnv1a64Prime;
}

constexpr u64 FnvMixU64(u64 h, u64 v) noexcept {
  for (int i = 0; i < 8; ++i) {
    h = FnvMixByte(h, static_cast<u8>((v >> (i * 8)) & 0xFFu));
  }
  return h;
}

} /* namespace detail */

/// Identity of everything that must match for C++ objects to cross a library boundary: compiler and
/// version, language and standard library version, target platform, build flags affecting layout or
/// behaviour (NDEBUG, exceptions, RTTI, sanitizers, deterministic FP, profiling, physics precision)
/// and the size of core boundary types. Equal hashes are necessary, not sufficient: engine headers
/// that differ elsewhere are not detected.
constexpr u64 ComputeToolchainAbiHash() noexcept {
  u64 h = ::mosaic::base::kFnv1a64Offset;

#if defined(__clang__)
  h = detail::FnvMixU64(h, 1u);
  h = detail::FnvMixU64(h, static_cast<u64>(__clang_major__));
  h = detail::FnvMixU64(h, static_cast<u64>(__clang_minor__));
  h = detail::FnvMixU64(h, static_cast<u64>(__clang_patchlevel__));
#elif defined(_MSC_VER)
  h = detail::FnvMixU64(h, 2u);
  h = detail::FnvMixU64(h, static_cast<u64>(_MSC_VER));
#elif defined(__GNUC__)
  h = detail::FnvMixU64(h, 3u);
  h = detail::FnvMixU64(h, static_cast<u64>(__GNUC__));
  h = detail::FnvMixU64(h, static_cast<u64>(__GNUC_MINOR__));
  h = detail::FnvMixU64(h, static_cast<u64>(__GNUC_PATCHLEVEL__));
#else
  h = detail::FnvMixU64(h, 0u);
#endif

#if defined(_MSC_FULL_VER)
  h = detail::FnvMixU64(h, static_cast<u64>(_MSC_FULL_VER));
#else
  h = detail::FnvMixU64(h, 0u);
#endif

  h = detail::FnvMixU64(h, static_cast<u64>(__cplusplus));
  h = detail::FnvMixU64(h, static_cast<u64>(sizeof(void *)));

#if defined(_LIBCPP_VERSION)
  h = detail::FnvMixU64(h, 10u);
  h = detail::FnvMixU64(h, static_cast<u64>(_LIBCPP_VERSION));
#elif defined(_GLIBCXX_RELEASE)
  h = detail::FnvMixU64(h, 20u);
  h = detail::FnvMixU64(h, static_cast<u64>(_GLIBCXX_RELEASE));
#elif defined(_MSVC_STL_VERSION)
  h = detail::FnvMixU64(h, 30u);
  h = detail::FnvMixU64(h, static_cast<u64>(_MSVC_STL_VERSION));
#else
  h = detail::FnvMixU64(h, 0u);
#endif

#if defined(NDEBUG)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(__cpp_rtti) || defined(_CPPRTTI)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(_WIN32)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(__linux__)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(__APPLE__)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(__MINGW32__)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(_UCRT)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(__x86_64__)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(__aarch64__)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(__SANITIZE_ADDRESS__)
  h = detail::FnvMixByte(h, 1u);
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(__SANITIZE_THREAD__)
  h = detail::FnvMixByte(h, 1u);
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(__SANITIZE_UNDEFINED__)
  h = detail::FnvMixByte(h, 1u);
#elif defined(__has_feature)
#if __has_feature(undefined_behavior_sanitizer)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(_GLIBCXX_USE_CXX11_ABI)
  h = detail::FnvMixByte(h, static_cast<u8>(_GLIBCXX_USE_CXX11_ABI ? 2u : 1u));
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(_DLL)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif
#if defined(_MT)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif
#if defined(_DEBUG)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(_GLIBCXX_DEBUG)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(_ITERATOR_DEBUG_LEVEL)
  h = detail::FnvMixU64(h, static_cast<u64>(_ITERATOR_DEBUG_LEVEL) + 1u);
#else
  h = detail::FnvMixU64(h, 0u);
#endif

#if defined(MOSAIC_SHARED_BUILD) && MOSAIC_SHARED_BUILD
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(MOSAIC_NO_EXCEPTIONS)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(MOSAIC_NO_RTTI)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(MOSAIC_DETERMINISTIC_FP) && MOSAIC_DETERMINISTIC_FP
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(MOSAIC_ENABLE_TRACY) || defined(TRACY_ENABLE)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

#if defined(JPH_DOUBLE_PRECISION)
  h = detail::FnvMixByte(h, 1u);
#else
  h = detail::FnvMixByte(h, 0u);
#endif

  h = detail::FnvMixU64(h, static_cast<u64>(sizeof(std::string)));
  h = detail::FnvMixU64(h, static_cast<u64>(sizeof(std::vector<int>)));
  h = detail::FnvMixU64(h, static_cast<u64>(sizeof(SemVer)));
  h = detail::FnvMixU64(h, static_cast<u64>(alignof(SemVer)));
  h = detail::FnvMixU64(h, static_cast<u64>(sizeof(SemVerRange)));
  h = detail::FnvMixU64(h, static_cast<u64>(sizeof(Error)));
  return h;
}

inline constexpr u64 kToolchainAbiHash = ComputeToolchainAbiHash();

/// Fails with InvalidArgument when `module_abi_hash` differs from this binary's kToolchainAbiHash.
inline VoidResult VerifyToolchainAbi(u64 module_abi_hash) {
  if (module_abi_hash == kToolchainAbiHash)
    return {};
  return std::unexpected(Error{ErrorCategory::InvalidArgument,
                               std::format("Toolchain ABI hash mismatch: module {:016x}, host "
                                           "{:016x}; rebuild the module with the host toolchain",
                                           module_abi_hash, kToolchainAbiHash)});
}

} /* namespace mosaic */
