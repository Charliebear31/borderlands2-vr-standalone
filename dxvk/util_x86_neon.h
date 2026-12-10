// The few SSE intrinsics dxvk-native 1.9.2 uses (util_bit.h, util_vector.h, sync_spinlock.h),
// done with NEON for the Quest (arm64) build. Copied to src/util/ by bl2vr/tools/build-dxvk.ps1.
#pragma once
#include <arm_neon.h>
#include <cstdint>

typedef int32x4_t __m128i;
typedef float32x4_t __m128;

static inline void _mm_pause() { __asm__ __volatile__("yield"); }

static inline __m128i _mm_load_si128(const __m128i *p) { return vld1q_s32(reinterpret_cast<const int32_t *>(p)); }
static inline __m128i _mm_cmpeq_epi8(__m128i a, __m128i b) {
  return vreinterpretq_s32_u8(vceqq_u8(vreinterpretq_u8_s32(a), vreinterpretq_u8_s32(b)));
}
static inline __m128i _mm_and_si128(__m128i a, __m128i b) { return vandq_s32(a, b); }
// bit i = top bit of byte i
static inline int _mm_movemask_epi8(__m128i a) {
  uint8x16_t hi = vshrq_n_u8(vreinterpretq_u8_s32(a), 7);
  static const int8_t sh[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7 };
  uint8x16_t v = vshlq_u8(hi, vld1q_s8(sh));
  return int(vaddv_u8(vget_low_u8(v))) | (int(vaddv_u8(vget_high_u8(v))) << 8);
}

static inline __m128 _mm_load_ps(const float *p) { return vld1q_f32(p); }
static inline void _mm_store_ps(float *p, __m128 a) { vst1q_f32(p, a); }
static inline __m128 _mm_cmpeq_ps(__m128 a, __m128 b) { return vreinterpretq_f32_u32(vceqq_f32(a, b)); }
static inline __m128 _mm_and_ps(__m128 a, __m128 b) {
  return vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(a), vreinterpretq_u32_f32(b)));
}
