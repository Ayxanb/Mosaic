#include "simd_internal.hpp"

#if MOSAIC_SIMD_AVX2
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif
#if MOSAIC_SIMD_NEON && defined(MOSAIC_PLATFORM_LINUX)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

namespace mosaic::core::simd {
namespace {

#if MOSAIC_SIMD_AVX2
bool SupportsAvx2() noexcept {
  constexpr unsigned int cpu_avx = (1u << 27) | (1u << 28);
  constexpr unsigned int avx2 = 1u << 5;
#if defined(_MSC_VER)
  int registers[4];
  __cpuid(registers, 0);
  if (registers[0] < 7)
    return false;
  __cpuid(registers, 1);
  if ((static_cast<unsigned int>(registers[2]) & cpu_avx) != cpu_avx || (_xgetbv(0) & 6u) != 6u)
    return false;
  __cpuidex(registers, 7, 0);
  return (static_cast<unsigned int>(registers[1]) & avx2) != 0;
#else
  if (__get_cpuid_max(0, nullptr) < 7)
    return false;
  unsigned int eax, ebx, ecx, edx;
  __cpuid(1, eax, ebx, ecx, edx);
  if ((ecx & cpu_avx) != cpu_avx)
    return false;
  unsigned int xcr0_lo, xcr0_hi;
  __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0));
  if ((xcr0_lo & 6u) != 6u)
    return false;
  __cpuid_count(7, 0, eax, ebx, ecx, edx);
  return (ebx & avx2) != 0;
#endif
}
#endif

const detail::Kernels *SelectKernels() noexcept {
#if MOSAIC_SIMD_AVX2
  if (SupportsAvx2())
    return &detail::kAvx2;
#elif MOSAIC_SIMD_NEON
#if defined(MOSAIC_PLATFORM_LINUX)
  if (!(getauxval(AT_HWCAP) & HWCAP_ASIMD))
    return nullptr;
#endif
  return &detail::kNeon;
#endif
  return nullptr;
}

const detail::Kernels *Kernels() noexcept {
  static const auto *const selected = SelectKernels();
  return selected;
}

void CheckBounds(AabbSoA boxes, size_t count) noexcept {
  for (size_t axis = 0; axis < 3; ++axis) {
    MOSAIC_CHECK(boxes.min[axis].size() == count && boxes.max[axis].size() == count,
                 "SIMD bounds spans must have the same length as the output");
  }
}

bool Outside(AabbSoA boxes, size_t index, const FrustumPlanes &planes) noexcept {
  if (boxes.min[0][index] > boxes.max[0][index] || boxes.min[1][index] > boxes.max[1][index] ||
      boxes.min[2][index] > boxes.max[2][index])
    return false;
  for (const auto &plane : planes) {
    const f32 x = plane.x * (plane.x >= 0 ? boxes.max[0][index] : boxes.min[0][index]);
    const f32 y = plane.y * (plane.y >= 0 ? boxes.max[1][index] : boxes.min[1][index]);
    const f32 z = plane.z * (plane.z >= 0 ? boxes.max[2][index] : boxes.min[2][index]);
    if (x + y + z + plane.w < 0.0f)
      return true;
  }
  return false;
}

bool Overlap(AabbSoA left, AabbSoA right, size_t index) noexcept {
  for (size_t axis = 0; axis < 3; ++axis) {
    const f32 left_min = left.min[axis][index], left_max = left.max[axis][index];
    const f32 right_min = right.min[axis][index], right_max = right.max[axis][index];
    if (!(left_min <= left_max && right_min <= right_max && left_min <= right_max &&
          right_min <= left_max))
      return false;
  }
  return true;
}

template <typename T> bool FieldFits(size_t offset, size_t stride) noexcept {
  return offset <= stride && sizeof(T) <= stride - offset;
}

} /* namespace */

Backend ActiveBackend() noexcept {
  const auto *kernels = Kernels();
  return kernels ? kernels->backend : Backend::Scalar;
}

void CullFrustum(AabbSoA boxes, const FrustumPlanes &planes, std::span<u8> outside) noexcept {
  CheckBounds(boxes, outside.size());
  const auto *kernels = Kernels();
  const size_t first = kernels ? kernels->cull(boxes, planes, outside) : 0;
  for (size_t index = first; index < outside.size(); ++index)
    outside[index] = static_cast<u8>(Outside(boxes, index, planes));
}

void OverlapAabbs(AabbSoA left, AabbSoA right, std::span<u8> overlap) noexcept {
  CheckBounds(left, overlap.size());
  CheckBounds(right, overlap.size());
  const auto *kernels = Kernels();
  const size_t first = kernels ? kernels->overlap(left, right, overlap) : 0;
  for (size_t index = first; index < overlap.size(); ++index)
    overlap[index] = static_cast<u8>(Overlap(left, right, index));
}

void ComposeTrs(TrsRecords input, MatrixRecords output) noexcept {
  if (input.bytes.empty() && output.bytes.empty())
    return;
  MOSAIC_CHECK(FieldFits<glm::vec3>(input.position_offset, input.stride) &&
                   FieldFits<glm::quat>(input.rotation_offset, input.stride) &&
                   FieldFits<glm::vec3>(input.scale_offset, input.stride) &&
                   FieldFits<glm::mat4>(output.matrix_offset, output.stride),
               "SIMD transform fields must fit their records");
  const size_t count = input.bytes.size() / input.stride;
  MOSAIC_CHECK(input.bytes.size() % input.stride == 0 && output.bytes.size() % output.stride == 0 &&
                   output.bytes.size() / output.stride == count,
               "SIMD transform views must have the same number of whole records");
  const auto *kernels = Kernels();
  const size_t first = kernels ? kernels->compose(input, output, count) : 0;
  for (size_t index = first; index < count; ++index) {
    const auto *record = input.bytes.data() + index * input.stride;
    const auto scale = detail::Read<glm::vec3>(record, input.scale_offset);
    auto matrix = glm::mat4_cast(detail::Read<glm::quat>(record, input.rotation_offset));
    matrix[0] *= scale.x;
    matrix[1] *= scale.y;
    matrix[2] *= scale.z;
    matrix[3] = glm::vec4(detail::Read<glm::vec3>(record, input.position_offset), 1.0f);
    detail::Write(output, index, matrix);
  }
}

} /* namespace mosaic::core::simd */
