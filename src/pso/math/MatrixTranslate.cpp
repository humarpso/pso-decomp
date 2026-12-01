#include "pso/math/MatrixTranslate.h"

// {0.0f, 1.0f}: matrix_apply_translation reads its 1.0f (the Dolphin SDK keeps the same table as Unit01 in mtx.c).
static f32 Unit01[] = {0.0f, 1.0f};

#ifdef __MWERKS__
asm void matrix_apply_translation(MtxP m, f32 x, f32 y, f32 z) {
#include "orig_asm/pso/math/MatrixTranslate/matrix_apply_translation.inc"
}
#else
void matrix_apply_translation(MtxP m, f32 x, f32 y, f32 z) {
    s32 i;
    for (i = 0; i < 3; i++) {
        m[i][3] += m[i][0] * x + m[i][1] * y + m[i][2] * z;
    }
}
#endif
