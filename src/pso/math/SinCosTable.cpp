#include "types.h"
#include "pso/math/FloatRound.h"
#include "pso/math/AngleLookup.h"
#include <math.h>

#pragma push
#pragma scheduling off
f32 round_away_from_zero(f32 value) {
#ifdef __PSP__
    return value < 0.0f ? -ceilf(-value) : ceilf(value); // single precision: the PSP has no double FPU
#endif
    if (value < 0.0f) {
        return -(f32) ceil(-value);
    }
    return (f32) ceil((f64) value);
}
#pragma pop

#ifdef __MWERKS__
asm f32 sin_table_lookup(s32 angle) {
#include "orig_asm/pso/math/SinCosTable/sin_table_lookup.inc"
}
#else
f32 sin_table_lookup(s32 angle) {
#ifdef __PSP__
    return psp_sin_lookup((u32)angle);
#else
    return sin_cos_table[(u32)angle & 0xFFFF].sin;
#endif
}
#endif

#ifdef __MWERKS__
asm f32 cos_table_lookup(s32 angle) {
#include "orig_asm/pso/math/SinCosTable/cos_table_lookup.inc"
}
#else
f32 cos_table_lookup(s32 angle) {
#ifdef __PSP__
    return psp_cos_lookup((u32)angle);
#else
    return sin_cos_table[(u32)angle & 0xFFFF].cos;
#endif
}
#endif
