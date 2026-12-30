#pragma once

// Asset identity (AssetGuid, AssetRef) in mosaic::assets, homed under ecs/ as a dependency-free
// header so that any mid-tier module, including the strictly layered ones, can store an asset
// reference in a component without depending on assets/.
#include <cstdio>
#include <functional>
#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/reflect.hpp>

namespace mosaic::assets {

/// 128-bit random asset id, stored in a `.meta` sidecar so references survive renames and moves.
/// All zeros means none.
struct AssetGuid {
  u64 hi = 0;
  u64 lo = 0;

  [[nodiscard]] constexpr bool IsValid() const noexcept { return hi != 0 || lo != 0; }
  constexpr bool operator==(const AssetGuid &) const noexcept = default;

  /// 32 lowercase hex chars; empty GUID -> all zeros.
  [[nodiscard]] std::string ToString() const {
    char buf[33];
    std::snprintf(buf, sizeof(buf), "%016llx%016llx", static_cast<unsigned long long>(hi),
                  static_cast<unsigned long long>(lo));
    return std::string(buf, 32);
  }

  /// Parses 32 hex digits of either case; returns the invalid GUID on malformed input.
  [[nodiscard]] static AssetGuid FromString(std::string_view s) {
    AssetGuid g{};
    if (s.size() != 32)
      return g;
    auto parse = [](std::string_view part, u64 &out) -> bool {
      u64 v = 0;
      for (char c : part) {
        v <<= 4;
        if (c >= '0' && c <= '9')
          v |= static_cast<u64>(c - '0');
        else if (c >= 'a' && c <= 'f')
          v |= static_cast<u64>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
          v |= static_cast<u64>(c - 'A' + 10);
        else
          return false;
      }
      out = v;
      return true;
    };
    if (!parse(s.substr(0, 16), g.hi) || !parse(s.substr(16, 16), g.lo))
      return AssetGuid{};
    return g;
  }

  /// Fresh random GUID, never the invalid one. Thread-safe.
  [[nodiscard]] MOSAIC_ECS_API static AssetGuid Generate();
};

/// Reference to an asset by GUID, virtual path, or both.
struct AssetRef {
  AssetGuid guid{};
  std::string path{};

  AssetRef() = default;
  AssetRef(std::string p) : path(std::move(p)) {}
  AssetRef(std::string_view p) : path(p) {}
  AssetRef(const char *p) : path(p ? p : "") {}
  AssetRef(AssetGuid g, std::string p = {}) : guid(g), path(std::move(p)) {}

  [[nodiscard]] bool IsValid() const noexcept { return guid.IsValid() || !path.empty(); }
  [[nodiscard]] const std::string &Path() const noexcept { return path; }
  [[nodiscard]] const AssetGuid &Guid() const noexcept { return guid; }
  [[nodiscard]] bool Empty() const noexcept { return !IsValid(); }
  bool operator==(const AssetRef &) const = default;
};

} // namespace mosaic::assets

#include <mosaic/base/hash.hpp>

template <> struct std::hash<mosaic::assets::AssetGuid> {
  std::size_t operator()(const mosaic::assets::AssetGuid &g) const noexcept {
    return static_cast<std::size_t>(mosaic::base::HashCombine64(g.hi, g.lo));
  }
};

template <> struct mosaic::TextCodec<mosaic::assets::AssetGuid> {
  static constexpr bool enabled = true;
  [[nodiscard]] static bool Write(const assets::AssetGuid &value, std::string &out) {
    out = value.ToString();
    return true;
  }
  [[nodiscard]] static bool Read(std::string_view text, assets::AssetGuid &out) {
    out = assets::AssetGuid::FromString(text);
    // FromString maps malformed text to the empty GUID; accept only its real spelling.
    return out.IsValid() || text == assets::AssetGuid{}.ToString();
  }
};

// Makes a component field of this type serializable.
MOSAIC_REFLECT_BEGIN(::mosaic::assets::AssetRef)
MOSAIC_REFLECT_FIELD(guid)
MOSAIC_REFLECT_FIELD(path)
MOSAIC_REFLECT_END()
