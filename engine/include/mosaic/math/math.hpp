#pragma once

// Shared GLM configuration and includes; use glm types directly.

// Match the public build definitions when GLM is included before this header.
#ifndef GLM_FORCE_DEPTH_ZERO_TO_ONE
#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#endif
#ifndef GLM_FORCE_RADIANS
#define GLM_FORCE_RADIANS
#endif
// Match the on-disk layout used by serialised scenes (w-first quats).
#ifndef GLM_FORCE_QUAT_DATA_WXYZ
#define GLM_FORCE_QUAT_DATA_WXYZ
#endif
// Stricter constructors catch accidental scalar -> vector conversions.
#ifndef GLM_FORCE_EXPLICIT_CTOR
#define GLM_FORCE_EXPLICIT_CTOR
#endif
// Enables glm/gtx/ headers (norm, quaternion, ...).
#ifndef GLM_ENABLE_EXPERIMENTAL
#define GLM_ENABLE_EXPERIMENTAL
#endif

#include <mosaic/base/defines.hpp>

#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/epsilon.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtx/euler_angles.hpp>
#include <glm/gtx/matrix_decompose.hpp>
#include <glm/gtx/norm.hpp>
#include <glm/gtx/quaternion.hpp>

namespace mosaic::math {

/// Extract a unit rotation quaternion from an upper-left 3x3 transform basis. Normalizes columns to
/// strip scale, flips column 0 if determinant < 0 to remove reflection, and returns identity on
/// degenerate or non-finite input.
[[nodiscard]] MOSAIC_INLINE glm::quat RotationFromMat3(const glm::mat3 &m) noexcept {
  glm::mat3 basis = m;
  for (int i = 0; i < 3; ++i) {
    const f32 len = glm::length(basis[i]);
    if (!std::isfinite(len) || len < 1e-7f)
      return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    basis[i] /= len;
  }
  if (glm::determinant(basis) < 0.0f)
    basis[0] = -basis[0];
  const glm::quat q = glm::quat_cast(basis);
  const f32 qlen = glm::length(q);
  if (!std::isfinite(qlen) || qlen < 1e-7f)
    return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
  return q / qlen;
}

} // namespace mosaic::math
