#include "types.h"
#include "pso/math/FloatRounding.h"
#include <math.h>

f32 ceil_to_float(f32 value) {
#ifdef __PSP__
    return ceilf(value); // single precision: the PSP has no double FPU
#endif
    return (f32)ceil((f64)value);
}
