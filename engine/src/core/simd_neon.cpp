#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif

#include <cstring>

#include "simd_internal.hpp"

namespace mosaic::core::simd::detail {
namespace {

struct Neon {
  using Value = float32x4_t;
  using Mask = uint32x4_t;
  static constexpr size_t width = 4;

  static Value Load(const f32 *p) noexcept { return vld1q_f32(p); }
  static void Store(f32 *p, Value v) noexcept { vst1q_f32(p, v); }
  static Value Splat(f32 x) noexcept { return vdupq_n_f32(x); }
  static Value Add(Value a, Value b) noexcept { return vaddq_f32(a, b); }
  static Value Sub(Value a, Value b) noexcept { return vsubq_f32(a, b); }
  static Value Mul(Value a, Value b) noexcept { return vmulq_f32(a, b); }
  static Value Select(Mask mask, Value if_true, Value if_false) noexcept {
    return vbslq_f32(mask, if_true, if_false);
  }
  static Mask Lt(Value a, Value b) noexcept { return vcltq_f32(a, b); }
  static Mask Le(Value a, Value b) noexcept { return vcleq_f32(a, b); }
  static Mask ZeroMask() noexcept { return vdupq_n_u32(0); }
  static Mask And(Mask a, Mask b) noexcept { return vandq_u32(a, b); }
  static Mask Or(Mask a, Mask b) noexcept { return vorrq_u32(a, b); }
  static Mask AndNot(Mask a, Mask b) noexcept { return vbicq_u32(a, b); }
  static void WriteMask(Mask value, u8 *p) noexcept {
    const uint32x4_t ones = vshrq_n_u32(value, 31);
    const uint16x4_t packed16 = vmovn_u32(ones);
    const uint8x8_t packed8 = vmovn_u16(vcombine_u16(packed16, packed16));
    const u32 bits = vget_lane_u32(vreinterpret_u32_u8(packed8), 0);
    std::memcpy(p, &bits, sizeof(bits));
  }
};

using Simd = VectorKernels<Neon>;

} /* namespace */

const Kernels kNeon{Backend::Neon, Simd::Cull, Simd::Overlap, Simd::Compose};

} /* namespace mosaic::core::simd::detail */
