#pragma once

#include <array>
#include <cstddef>
#include <span>

#include <mosaic/base/defines.hpp>

namespace mosaic::core::simd {

enum class Backend : u8 { Scalar, Avx2, Neon };

struct AabbSoA {
  std::array<std::span<const f32>, 3> min;
  std::array<std::span<const f32>, 3> max;
};

struct alignas(16) Plane4 {
  f32 x = 0.0f;
  f32 y = 0.0f;
  f32 z = 0.0f;
  f32 w = 0.0f;
};

using FrustumPlanes = std::array<Plane4, 6>;

/// Byte views of whole records. Each field offset is relative to one record.
struct TrsRecords {
  std::span<const std::byte> bytes;
  size_t stride;
  size_t position_offset;
  size_t rotation_offset;
  size_t scale_offset;
};

struct MatrixRecords {
  std::span<std::byte> bytes;
  size_t stride;
  size_t matrix_offset;
};

[[nodiscard]] MOSAIC_CORE_API Backend ActiveBackend() noexcept;

/// Sets outside[i] to 1 when box i lies entirely on the negative side (n.p + w < 0) of any plane,
/// else 0. Inverted boxes are reported as not outside. All spans must match the output's length
/// (MOSAIC_CHECK).
MOSAIC_CORE_API void CullFrustum(AabbSoA boxes, const FrustumPlanes &planes,
                                 std::span<u8> outside) noexcept;

/// One result per corresponding pair. Touching bounds count as overlapping.
MOSAIC_CORE_API void OverlapAabbs(AabbSoA left, AabbSoA right, std::span<u8> overlap) noexcept;

/// Compose T * R * S into column-major matrices. Both views contain the same number of records.
/// Their storage must not overlap. Rotation is used as given.
MOSAIC_CORE_API void ComposeTrs(TrsRecords input, MatrixRecords output) noexcept;

} // namespace mosaic::core::simd
