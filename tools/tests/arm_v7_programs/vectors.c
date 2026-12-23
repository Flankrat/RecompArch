/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A program for test_arm_v7_programs.py that uses NEON through arm_neon.h, as a game's own code does.
 * The PC has no arm_neon.h, so every function stands here twice: with NEON and in plain C. On ARM the
 * two are compared, and the answer is how many differ. */
#include <stdint.h>
#ifdef __ARM_NEON
#include <arm_neon.h>

typedef uint32_t u32;
#define NOINLINE __attribute__((noinline))
static u32 state;
static u32 next(void)
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}
static float number(void) { return (float)(int32_t)next() * 0x1p-28f; }

static NOINLINE void multiply(float* out, const float* a, const float* b)      /* 4x4 matrices */
{
    const float32x4x4_t m = vld4q_f32(a);
    const float32x4_t c0 = vld1q_f32(a), c1 = vld1q_f32(a + 4), c2 = vld1q_f32(a + 8), c3 = vld1q_f32(a + 12);
    (void)m;
    for (int i = 0; i < 4; i++)
    {
        const float32x4_t v = vld1q_f32(b + 4 * i);
        float32x4_t r = vmulq_lane_f32(c0, vget_low_f32(v), 0);
        r = vmlaq_lane_f32(r, c1, vget_low_f32(v), 1);
        r = vmlaq_lane_f32(r, c2, vget_high_f32(v), 0);
        r = vmlaq_lane_f32(r, c3, vget_high_f32(v), 1);
        vst1q_f32(out + 4 * i, r);
    }
}
static NOINLINE void transpose(float* out, const float* a)
{
    vst1q_f32(out, vld4q_f32(a).val[0]), vst1q_f32(out + 4, vld4q_f32(a).val[1]);
    vst1q_f32(out + 8, vld4q_f32(a).val[2]), vst1q_f32(out + 12, vld4q_f32(a).val[3]);
}
static NOINLINE u32 sum_of_bytes(const uint8_t* p, int n)
{
    uint32x4_t s = vdupq_n_u32(0);
    for (int i = 0; i < n; i += 16) s = vpadalq_u16(s, vpaddlq_u8(vld1q_u8(p + i)));
    const uint32x2_t h = vadd_u32(vget_low_u32(s), vget_high_u32(s));
    return vget_lane_u32(vpadd_u32(h, h), 0);
}
static NOINLINE void blend(uint8_t* out, const uint8_t* a, const uint8_t* b, uint8_t by)     /* 16 pixels rgba */
{
    const uint8x16x4_t x = vld4q_u8(a), y = vld4q_u8(b);
    uint8x16x4_t r;
    for (int k = 0; k < 4; k++)
    {
        uint16x8_t low = vmull_u8(vget_low_u8(x.val[k]), vdup_n_u8(by)), high = vmull_u8(vget_high_u8(x.val[k]), vdup_n_u8(by));
        low = vmlal_u8(low, vget_low_u8(y.val[k]), vdup_n_u8((uint8_t)(255 - by)));
        high = vmlal_u8(high, vget_high_u8(y.val[k]), vdup_n_u8((uint8_t)(255 - by)));
        r.val[k] = vcombine_u8(vqrshrn_n_u16(low, 8), vqrshrn_n_u16(high, 8));
    }
    vst4q_u8(out, r);
}
static NOINLINE void louder(int16_t* out, const int16_t* a, int16_t by)
{
    for (int i = 0; i < 32; i += 8) vst1q_s16(out + i, vqrdmulhq_n_s16(vqshlq_n_s16(vld1q_s16(a + i), 2), by));
}

static float fa[16], fb[16], fc[16];
static uint8_t ba[64], bb[64], bc[64];
static int16_t sa[32], sc[32];

u32 test_main(u32 seed)
{
    u32 wrong = 0;
    state = seed | 1;
    for (int round = 0; round < 20; round++)
    {
        for (int i = 0; i < 16; i++) fa[i] = number(), fb[i] = number();
        multiply(fc, fa, fb);
        for (int i = 0; i < 4; i++)
            for (int k = 0; k < 4; k++)
            {
                volatile float r = fa[k] * fb[4 * i], t;
                for (int n = 1; n < 4; n++) t = fa[4 * n + k] * fb[4 * i + n], r = r + t;
                wrong += r != fc[4 * i + k];
            }
        transpose(fc, fa);
        for (int i = 0; i < 16; i++) wrong += fc[i] != fa[(i & 3) * 4 + (i >> 2)];
        u32 sum = 0;
        for (int i = 0; i < 64; i++) ba[i] = (uint8_t)next(), bb[i] = (uint8_t)next(), sum += ba[i];
        wrong += sum_of_bytes(ba, 64) != sum;
        const u32 by = next() & 255;
        blend(bc, ba, bb, (uint8_t)by);
        for (int i = 0; i < 64; i++)
        {
            u32 v = (ba[i] * by + bb[i] * (255 - by) + 128) >> 8;
            wrong += bc[i] != (v > 255 ? 255 : v);
        }
        for (int i = 0; i < 32; i++) sa[i] = (int16_t)(next() >> (i & 15));
        const int16_t gain = (int16_t)next();
        louder(sc, sa, gain);
        for (int i = 0; i < 32; i++)
        {
            int32_t v = sa[i] * 4;
            v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
            int64_t p = ((int64_t)v * gain * 2 + 0x8000) >> 16;
            wrong += sc[i] != (p > 32767 ? 32767 : (int16_t)p);
        }
    }
    return wrong;
}
#else
uint32_t test_main(uint32_t seed) { (void)seed; return 0; }
#endif
