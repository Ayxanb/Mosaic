#pragma once

// Each App owns a registry. Values can be retained while a caller is using
// them, including across deregistration. No module-defined vtables enter it.
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/inplace_function.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/base/type_id.hpp>

namespace mosaic::cvar {

namespace detail {

struct EmptyLockPolicy {};

// to_chars/from_chars: locale independent, and a written value reads back exactly.
template <typename FloatT> inline bool ParseFloat(std::string_view s, FloatT &out) noexcept {
  FloatT parsed{};
  const char *end = s.data() + s.size();
  const auto [ptr, ec] = std::from_chars(s.data(), end, parsed);
  if (ec != std::errc{} || ptr != end || !std::isfinite(parsed))
    return false;
  out = parsed;
  return true;
}

} // namespace detail

enum class CVarFlags : u32 {
  None = 0,
  Save = 1 << 0,     // persist to JSON across sessions
  ReadOnly = 1 << 1, // reject runtime modification
  Hidden = 1 << 2,   // omit from default host panel (still queryable)
  Clamp = 1 << 3,    // clamp to [min, max] on write
};
MOSAIC_ENUM_CLASS_BITWISE_OPERATORS(CVarFlags)

struct ICVar {
  virtual ~ICVar() = default;
  virtual std::string_view Name() const = 0;
  virtual std::string_view Description() const = 0;
  virtual std::string_view Category() const = 0;
  virtual CVarFlags Flags() const = 0;
  /// TypeIdOf the value type.
  virtual u64 TypeHash() const = 0;
  virtual void ResetToDefault() = 0;
  virtual std::string ToString() const = 0;
  /// Writes fail for a ReadOnly variable or a value its type cannot hold; the current value is then
  /// unchanged.
  [[nodiscard]] virtual VoidResult FromString(std::string_view s) = 0;

  virtual f64 AsF64() const = 0; // for sliders
  [[nodiscard]] virtual VoidResult SetF64(f64 v) = 0;
};

struct CVarRegistry;

/// Named runtime variable. Value and writes are thread-safe: arithmetic types are relaxed atomics,
/// others are copied under a mutex. Without the Clamp flag the limits are ignored.
template <typename T> struct CVar final : ICVar {
private:
  static constexpr bool kIsAtomic = std::is_arithmetic_v<T>;
  using Storage = std::conditional_t<kIsAtomic, std::atomic<T>, T>;
  using LockPolicy = std::conditional_t<kIsAtomic, detail::EmptyLockPolicy, std::mutex>;

  const std::string name, description, category;
  Storage storage_;
#if defined(_MSC_VER) && !defined(__clang__)
  [[msvc::no_unique_address]] mutable LockPolicy mutex_{};
#else
  [[no_unique_address]] mutable LockPolicy mutex_{};
#endif
  const T default_value, min, max;
  const CVarFlags flags;

  T Load() const noexcept(kIsAtomic) {
    if constexpr (kIsAtomic)
      return storage_.load(std::memory_order_relaxed);
    else {
      std::lock_guard lock(mutex_);
      return storage_;
    }
  }
  void Store(T v) noexcept(kIsAtomic) {
    if constexpr (kIsAtomic)
      storage_.store(v, std::memory_order_relaxed);
    else {
      std::lock_guard lock(mutex_);
      storage_ = std::move(v);
    }
  }

public:
  CVar(const char *n, const char *desc, const char *cat, T def, T vmin, T vmax,
       CVarFlags f = CVarFlags::Save)
      : name(n), description(desc), category(cat), storage_(def), default_value(def), min(vmin),
        max(vmax), flags(f) {}

  CVar(const CVar &) = delete;
  CVar &operator=(const CVar &) = delete;

  /// Hot-path accessor: relaxed atomic load for scalars, mutex-guarded copy for non-atomic types
  /// such as std::string.
  [[nodiscard]] T Value() const noexcept(kIsAtomic) { return Load(); }

  /// Implicit conversion to T for transparent use in expressions.
  operator T() const noexcept(kIsAtomic) { return Value(); }

  /// Clamps if the Clamp flag is set; silently ignored for a ReadOnly variable or a non-finite
  /// floating-point value (use FromString or SetF64 to get an error).
  CVar &operator=(T v) {
    if (HasFlag(flags, CVarFlags::ReadOnly))
      return *this;
    if constexpr (std::is_floating_point_v<T>) {
      if (!std::isfinite(v))
        return *this;
    }
    if (HasFlag(flags, CVarFlags::Clamp))
      v = std::clamp(v, min, max);
    Store(std::move(v));
    return *this;
  }

  std::string_view Name() const override { return name; }
  std::string_view Description() const override { return description; }
  std::string_view Category() const override { return category; }
  CVarFlags Flags() const override { return flags; }
  u64 TypeHash() const override { return static_cast<u64>(::mosaic::TypeIdOf<T>()); }

  void ResetToDefault() override { Store(default_value); }
  f64 AsF64() const override {
    if constexpr (std::is_arithmetic_v<T>)
      return static_cast<f64>(Value());
    else
      return 0.0;
  }

  [[nodiscard]] VoidResult SetF64(f64 v) override {
    if (HasFlag(flags, CVarFlags::ReadOnly))
      return Rejected("is read-only");
    if constexpr (std::is_same_v<T, bool>) {
      if (!std::isfinite(v))
        return Rejected("needs a finite value");
      *this = static_cast<T>(v >= 0.5);
      return {};
    } else if constexpr (std::is_arithmetic_v<T>) {
      if (!std::isfinite(v) || v < std::numeric_limits<T>::lowest() ||
          v > std::numeric_limits<T>::max())
        return Rejected("cannot hold that number");
      *this = static_cast<T>(v);
      return {};
    } else
      return Rejected("is not numeric");
  }

  std::string ToString() const override {
    const T value = Value();
    if constexpr (std::is_same_v<T, bool>)
      return value ? "true" : "false";
    else if constexpr (std::is_same_v<T, std::string>)
      return value;
    else if constexpr (std::is_arithmetic_v<T>) {
      char text[32]; // the shortest form of any f64 is 24 characters
      return std::string(text, std::to_chars(text, text + sizeof(text), value).ptr);
    } else
      return {};
  }

  [[nodiscard]] VoidResult FromString(std::string_view s) override {
    if (HasFlag(flags, CVarFlags::ReadOnly))
      return Rejected("is read-only");
    if constexpr (std::is_same_v<T, bool>) {
      if (s == "true" || s == "1") {
        *this = true;
        return {};
      }
      if (s == "false" || s == "0") {
        *this = false;
        return {};
      }
    } else if constexpr (std::is_same_v<T, std::string>) {
      *this = std::string(s);
      return {};
    } else if constexpr (std::is_same_v<T, f32> || std::is_same_v<T, f64>) {
      T parsed{};
      if (detail::ParseFloat(s, parsed)) {
        *this = parsed;
        return {};
      }
    } else if constexpr (std::is_same_v<T, i32> || std::is_same_v<T, u32>) {
      T parsed{};
      const char *begin = s.data();
      const char *end = s.data() + s.size();
      auto [ptr, ec] = std::from_chars(begin, end, parsed);
      if (ec == std::errc{} && ptr == end && ptr != begin) {
        *this = parsed;
        return {};
      }
    }
    if constexpr (!std::is_same_v<T, std::string>) {
      return Rejected("cannot parse '" + std::string(s) + "'");
    }
  }

private:
  [[nodiscard]] std::unexpected<Error> Rejected(std::string_view why) const {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "CVar '" + name + "' " + std::string(why)});
  }
};

/// Convenience aliases
using BoolCVar = CVar<bool>;
using IntCVar = CVar<i32>;
using FloatCVar = CVar<f32>;
using StringCVar = CVar<std::string>;

/// Thread-safe set of uniquely named CVars, one per App. Find returns shared ownership, so a
/// variable stays usable after Unregister.
struct CVarRegistry {
  MOSAIC_CORE_API CVarRegistry();
  MOSAIC_CORE_API ~CVarRegistry();

  /// Calls `fn` for every variable registered when the call started, without holding the registry
  /// lock.
  MOSAIC_CORE_API void ForEach(const InplaceFunction<void(ICVar &)> &fn);

  /// Find by name (exact match). Returns nullptr if not found.
  [[nodiscard]] MOSAIC_CORE_API std::shared_ptr<ICVar> Find(std::string_view name);

  /// Writes every Save-flagged variable as a flat JSON object of strings, replacing the file
  /// atomically. Numbers are written so that loading them gives the same value in any locale.
  [[nodiscard]] MOSAIC_CORE_API VoidResult SaveToFile(PathArg path);

  /// Load CVar values from a JSON file. Unknown, ReadOnly and unsaved names are skipped. Every
  /// value that parses is applied; the error then names those that did not. FileNotFound means
  /// nothing was saved yet.
  [[nodiscard]] MOSAIC_CORE_API VoidResult LoadFromFile(PathArg path);

  /// Reset all Save-flagged CVars to their defaults.
  MOSAIC_CORE_API void ResetAllToDefaults();

  /// Number of registered CVars.
  [[nodiscard]] MOSAIC_CORE_API u32 Count() const;

  /// Instantiated in core for bool, i32, u32, f32, f64 and std::string. Fails for a missing name or
  /// text, inverted clamp limits, or a name already taken.
  template <class T>
  [[nodiscard]] MOSAIC_CORE_API VoidResult Register(const char *name, const char *description,
                                                    const char *category, T initial, T low, T high,
                                                    CVarFlags flags = CVarFlags::Save);
  MOSAIC_CORE_API void Unregister(std::string_view name);

private:
  std::unique_ptr<struct CVarRegistryImpl> impl_;
  CVarRegistry(const CVarRegistry &) = delete;
  CVarRegistry &operator=(const CVarRegistry &) = delete;
};

} // namespace mosaic::cvar
