#include <immintrin.h>

#include "simd_internal.hpp"

namespace mosaic::core::simd::detail {
namespace {

struct Avx2 {
  using Value = __m256;
  using Mask = __m256;
  static constexpr size_t width = 8;

  static Value Load(const f32 *p) noexcept { return _mm256_loadu_ps(p); }
  static void Store(f32 *p, Value v) noexcept { _mm256_storeu_ps(p, v); }
  static Value Splat(f32 x) noexcept { return _mm256_set1_ps(x); }
  static Value Add(Value a, Value b) noexcept { return _mm256_add_ps(a, b); }
  static Value Sub(Value a, Value b) noexcept { return _mm256_sub_ps(a, b); }
  static Value Mul(Value a, Value b) noexcept { return _mm256_mul_ps(a, b); }
  static Value Select(Mask mask, Value if_true, Value if_false) noexcept {
    return _mm256_blendv_ps(if_false, if_true, mask);
  }
  static Mask Lt(Value a, Value b) noexcept { return _mm256_cmp_ps(a, b, _CMP_LT_OQ); }
  static Mask Le(Value a, Value b) noexcept { return _mm256_cmp_ps(a, b, _CMP_LE_OQ); }
  static Mask ZeroMask() noexcept { return _mm256_setzero_ps(); }
  static Mask And(Mask a, Mask b) noexcept { return _mm256_and_ps(a, b); }
  static Mask Or(Mask a, Mask b) noexcept { return _mm256_or_ps(a, b); }
  static Mask AndNot(Mask a, Mask b) noexcept { return _mm256_andnot_ps(b, a); }
  static void WriteMask(Mask value, u8 *p) noexcept {
    const __m256i ones = _mm256_srli_epi32(_mm256_castps_si256(value), 31);
    const __m128i lo = _mm256_castsi256_si128(ones);
    const __m128i hi = _mm256_extracti128_si256(ones, 1);
    const __m128i packed16 = _mm_packus_epi32(lo, hi);
    const __m128i packed8 = _mm_packus_epi16(packed16, packed16);
    _mm_storel_epi64(reinterpret_cast<__m128i *>(p), packed8);
  }
};

using Simd = VectorKernels<Avx2>;

} /* namespace */

const Kernels kAvx2{Backend::Avx2, Simd::Cull, Simd::Overlap, Simd::Compose};

} /* namespace mosaic::core::simd::detail */
