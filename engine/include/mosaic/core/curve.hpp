#pragma once

#include <mosaic/base/defines.hpp>

#include <algorithm>
#include <vector>

namespace mosaic::core {

/// How the segment that starts at a key is interpolated.
enum class CurveInterp : u8 { Constant = 0, Linear = 1, Cubic = 2 };

/// Tangents are in value units per time unit and only used by Cubic segments.
struct Keyframe {
  f32 time;
  f32 value;
  f32 in_tangent;
  f32 out_tangent;
  CurveInterp interp = CurveInterp::Linear;
};

/// Scalar keyframe curve. `keys` must be sorted by time; call SortKeys after editing it directly.
/// Not thread-safe for writes.
struct Curve {
  std::vector<Keyframe> keys;

  /// Inserts in time order, before any key at the same time, and returns its index.
  inline u32 AddKey(f32 time, f32 value, CurveInterp interp = CurveInterp::Linear) {
    const auto it = std::lower_bound(keys.begin(), keys.end(), time,
                                     [](const Keyframe &key, f32 time) { return key.time < time; });

    const auto inserted = keys.emplace(it, Keyframe{.time = time,
                                                    .value = value,
                                                    .in_tangent = 0.0f,
                                                    .out_tangent = 0.0f,
                                                    .interp = interp});

    return static_cast<u32>(inserted - keys.begin());
  }

  /// Out-of-range indices are ignored.
  inline void RemoveKey(u32 index) {
    if (index < keys.size())
      keys.erase(keys.begin() + index);
  }

  inline void SortKeys() {
    std::stable_sort(keys.begin(), keys.end(),
                     [](const Keyframe &a, const Keyframe &b) { return a.time < b.time; });
  }

  /// Value at `t`, held at the end keys outside their range; 0 for an empty curve. Cubic is
  /// Hermite.
  [[nodiscard]] inline f32 Evaluate(f32 t) const noexcept {
    if (keys.empty())
      return 0.0f;

    if (keys.size() == 1 || t <= keys.front().time)
      return keys.front().value;

    if (t >= keys.back().time)
      return keys.back().value;

    const auto next = std::upper_bound(
        keys.begin(), keys.end(), t, [](f32 time, const Keyframe &key) { return time < key.time; });

    const std::size_t i1 = static_cast<std::size_t>(next - keys.begin());
    const std::size_t i0 = i1 - 1;

    const Keyframe &k0 = keys[i0];
    const Keyframe &k1 = keys[i1];

    const f32 span = k1.time - k0.time;
    const f32 u = span > 0.0f ? (t - k0.time) / span : 0.0f;

    switch (k0.interp) {
    case CurveInterp::Constant:
      return k0.value;

    case CurveInterp::Cubic: {
      const f32 u2 = u * u;
      const f32 u3 = u2 * u;

      const f32 h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
      const f32 h10 = u3 - 2.0f * u2 + u;
      const f32 h01 = -2.0f * u3 + 3.0f * u2;
      const f32 h11 = u3 - u2;

      return h00 * k0.value + h10 * span * k0.out_tangent + h01 * k1.value +
             h11 * span * k1.in_tangent;
    }

    case CurveInterp::Linear:
    default:
      return k0.value + (k1.value - k0.value) * u;
    }
  }
};

} // namespace mosaic::core