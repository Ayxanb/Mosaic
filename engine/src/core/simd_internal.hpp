#pragma once

#include <cstring>
#include <type_traits>

#include <glm/gtc/quaternion.hpp>

#include <mosaic/core/simd.hpp>

namespace mosaic::core::simd::detail {

struct Kernels {
  Backend backend;
  size_t (*cull)(AabbSoA, const FrustumPlanes &, std::span<u8>) noexcept;
  size_t (*overlap)(AabbSoA, AabbSoA, std::span<u8>) noexcept;
  size_t (*compose)(TrsRecords, MatrixRecords, size_t) noexcept;
};

#if MOSAIC_SIMD_AVX2
extern const Kernels kAvx2;
#endif
#if MOSAIC_SIMD_NEON
extern const Kernels kNeon;
#endif

template <typename T> T Read(const std::byte *record, size_t offset) noexcept {
  static_assert(std::is_trivially_copyable_v<T>);
  T value;
  std::memcpy(&value, record + offset, sizeof(value));
  return value;
}

inline void Write(MatrixRecords output, size_t index, const glm::mat4 &matrix) noexcept {
  static_assert(std::is_trivially_copyable_v<glm::mat4>);
  std::memcpy(output.bytes.data() + index * output.stride + output.matrix_offset, &matrix,
              sizeof(matrix));
}

template <typename Vector> struct VectorKernels {
  using V = typename Vector::Value;
  using Mask = typename Vector::Mask;
  static constexpr size_t kWidth = Vector::width;

  static Mask Valid(const V (&min)[3], const V (&max)[3]) noexcept {
    return Vector::And(Vector::And(Vector::Le(min[0], max[0]), Vector::Le(min[1], max[1])),
                       Vector::Le(min[2], max[2]));
  }

  static void LoadBounds(AabbSoA boxes, size_t index, V (&min)[3], V (&max)[3]) noexcept {
    for (size_t axis = 0; axis < 3; ++axis) {
      min[axis] = Vector::Load(boxes.min[axis].data() + index);
      max[axis] = Vector::Load(boxes.max[axis].data() + index);
    }
  }

  static size_t Cull(AabbSoA boxes, const FrustumPlanes &planes, std::span<u8> output) noexcept {
    const size_t limit = output.size() / kWidth * kWidth;
    if (limit == 0)
      return 0;

    struct HoistedPlane {
      V nx;
      V ny;
      V nz;
      V w;
      Mask use_max_x;
      Mask use_max_y;
      Mask use_max_z;
    };

    const V zero = Vector::Splat(0.0f);
    HoistedPlane hoisted[6];
    for (size_t p = 0; p < 6; ++p) {
      hoisted[p].nx = Vector::Splat(planes[p].x);
      hoisted[p].ny = Vector::Splat(planes[p].y);
      hoisted[p].nz = Vector::Splat(planes[p].z);
      hoisted[p].w = Vector::Splat(planes[p].w);
      hoisted[p].use_max_x = Vector::Le(zero, hoisted[p].nx);
      hoisted[p].use_max_y = Vector::Le(zero, hoisted[p].ny);
      hoisted[p].use_max_z = Vector::Le(zero, hoisted[p].nz);
    }

    for (size_t index = 0; index < limit; index += kWidth) {
      V min[3], max[3];
      LoadBounds(boxes, index, min, max);
      Mask outside = Vector::ZeroMask();
      for (size_t p = 0; p < 6; ++p) {
        const HoistedPlane &plane = hoisted[p];
        const V x = Vector::Mul(plane.nx, Vector::Select(plane.use_max_x, max[0], min[0]));
        const V y = Vector::Mul(plane.ny, Vector::Select(plane.use_max_y, max[1], min[1]));
        const V z = Vector::Mul(plane.nz, Vector::Select(plane.use_max_z, max[2], min[2]));
        const V distance = Vector::Add(Vector::Add(Vector::Add(x, y), z), plane.w);
        outside = Vector::Or(outside, Vector::Lt(distance, zero));
      }
      Mask inverted = Vector::Or(Vector::Or(Vector::Lt(max[0], min[0]), Vector::Lt(max[1], min[1])),
                                 Vector::Lt(max[2], min[2]));
      Vector::WriteMask(Vector::AndNot(outside, inverted), output.data() + index);
    }
    return limit;
  }

  static size_t Overlap(AabbSoA left, AabbSoA right, std::span<u8> output) noexcept {
    const size_t limit = output.size() / kWidth * kWidth;
    for (size_t index = 0; index < limit; index += kWidth) {
      V left_min[3], left_max[3], right_min[3], right_max[3];
      LoadBounds(left, index, left_min, left_max);
      LoadBounds(right, index, right_min, right_max);
      Mask mask = Vector::And(Valid(left_min, left_max), Valid(right_min, right_max));
      for (size_t axis = 0; axis < 3; ++axis) {
        mask = Vector::And(mask, Vector::Le(left_min[axis], right_max[axis]));
        mask = Vector::And(mask, Vector::Le(right_min[axis], left_max[axis]));
      }
      Vector::WriteMask(mask, output.data() + index);
    }
    return limit;
  }

  static size_t Compose(TrsRecords input, MatrixRecords output, size_t count) noexcept {
    const size_t limit = count / kWidth * kWidth;
    for (size_t index = 0; index < limit; index += kWidth) {
      f32 rotation[4][kWidth], scale[3][kWidth];
      glm::vec3 position[kWidth];
      for (size_t lane = 0; lane < kWidth; ++lane) {
        const auto *record = input.bytes.data() + (index + lane) * input.stride;
        const auto q = Read<glm::quat>(record, input.rotation_offset);
        rotation[0][lane] = q.x;
        rotation[1][lane] = q.y;
        rotation[2][lane] = q.z;
        rotation[3][lane] = q.w;
        const auto s = Read<glm::vec3>(record, input.scale_offset);
        scale[0][lane] = s.x;
        scale[1][lane] = s.y;
        scale[2][lane] = s.z;
        position[lane] = Read<glm::vec3>(record, input.position_offset);
      }

      const V x = Vector::Load(rotation[0]), y = Vector::Load(rotation[1]);
      const V z = Vector::Load(rotation[2]), w = Vector::Load(rotation[3]);
      const V xx = Vector::Mul(x, x), yy = Vector::Mul(y, y), zz = Vector::Mul(z, z);
      const V xy = Vector::Mul(x, y), xz = Vector::Mul(x, z), yz = Vector::Mul(y, z);
      const V wx = Vector::Mul(w, x), wy = Vector::Mul(w, y), wz = Vector::Mul(w, z);
      const V sx = Vector::Load(scale[0]), sy = Vector::Load(scale[1]);
      const V sz = Vector::Load(scale[2]);
      const V one = Vector::Splat(1.0f), two = Vector::Splat(2.0f);
      const auto diag = [&](V a, V b, V s) {
        return Vector::Mul(Vector::Sub(one, Vector::Mul(two, Vector::Add(a, b))), s);
      };
      const auto off = [&](V a, V s) { return Vector::Mul(Vector::Mul(two, a), s); };

      f32 matrix[3][3][kWidth];
      Vector::Store(matrix[0][0], diag(yy, zz, sx));
      Vector::Store(matrix[0][1], off(Vector::Add(xy, wz), sx));
      Vector::Store(matrix[0][2], off(Vector::Sub(xz, wy), sx));
      Vector::Store(matrix[1][0], off(Vector::Sub(xy, wz), sy));
      Vector::Store(matrix[1][1], diag(xx, zz, sy));
      Vector::Store(matrix[1][2], off(Vector::Add(yz, wx), sy));
      Vector::Store(matrix[2][0], off(Vector::Add(xz, wy), sz));
      Vector::Store(matrix[2][1], off(Vector::Sub(yz, wx), sz));
      Vector::Store(matrix[2][2], diag(xx, yy, sz));

      for (size_t lane = 0; lane < kWidth; ++lane) {
        glm::mat4 result(1.0f);
        for (int column = 0; column < 3; ++column) {
          result[column] = {matrix[column][0][lane], matrix[column][1][lane],
                            matrix[column][2][lane], 0.0f};
        }
        result[3] = glm::vec4(position[lane], 1.0f);
        Write(output, index + lane, result);
      }
    }
    return limit;
  }
};

} /* namespace mosaic::core::simd::detail */
