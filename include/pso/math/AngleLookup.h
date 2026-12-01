#ifndef PSO_MATH_ANGLE_LOOKUP_H
#define PSO_MATH_ANGLE_LOOKUP_H

#include "types.h"

// One {sin, cos} pair per 1/65536 turn, built by init_sin_cos_table; the
// lookups below are the Ninja library's hand-written assembly.
typedef struct SinCosPair SinCosPair;
struct SinCosPair {
    f32 sin;
    f32 cos;
};

#ifdef __cplusplus
extern "C" {
#endif
extern SinCosPair *sin_cos_table;
f32 sin_table_lookup(s32 angle);
f32 cos_table_lookup(s32 angle);
#ifdef __PSP__
// The PSP keeps a quarter-resolution Q15 sine table (gjSystem.c, 32 KB)
// instead of the 512 KB float table; lookups interpolate between its steps.
extern const s16 psp_sin_q15[16385];
#endif
#ifdef __cplusplus
}
#endif

#ifdef __PSP__
static inline f32 psp_sin_lookup(u32 angle) {
    u32 i;
    s32 s0;
    angle &= 0xFFFF;
    i = angle >> 2;
    s0 = psp_sin_q15[i];
    return (f32)(s0 * 4 + (psp_sin_q15[i + 1] - s0) * (s32)(angle & 3)) * (1.0f / (32767.0f * 4.0f));
}
static inline f32 psp_cos_lookup(u32 angle) {
    return psp_sin_lookup(angle + 0x4000);
}
#endif

#endif
