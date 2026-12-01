/* Dolphin SDK matrix library on the PSP. The SDK writes these in paired-single
 * assembly; these are the same operations in C (the SDK's C_MTX reference
 * versions). The projection matrices (C_MTXFrustum, C_MTXPerspective,
 * C_MTXOrtho) are the SDK's own mtx44.c, built unchanged.
 *
 * GC_Mtx is a 3x4 row-major matrix: m[row][col], translation in column 3. */

#include <math.h>
#include <string.h>

#include <dolphin/mtx.h>

void PSMTXIdentity(GC_Mtx m) {
    memset(m, 0, sizeof(GC_Mtx));
    m[0][0] = m[1][1] = m[2][2] = 1.0f;
}

void PSMTXCopy(const GC_Mtx src, GC_Mtx dst) {
    if (src != dst) {
        memcpy(dst, src, sizeof(GC_Mtx));
    }
}

/* mAB = mA * mB; mAB may be either input. */
void PSMTXConcat(const GC_Mtx a, const GC_Mtx b, GC_Mtx ab) {
    GC_Mtx t;
    int i;
    for (i = 0; i < 3; i++) {
        t[i][0] = a[i][0] * b[0][0] + a[i][1] * b[1][0] + a[i][2] * b[2][0];
        t[i][1] = a[i][0] * b[0][1] + a[i][1] * b[1][1] + a[i][2] * b[2][1];
        t[i][2] = a[i][0] * b[0][2] + a[i][1] * b[1][2] + a[i][2] * b[2][2];
        t[i][3] = a[i][0] * b[0][3] + a[i][1] * b[1][3] + a[i][2] * b[2][3] + a[i][3];
    }
    memcpy(ab, t, sizeof(GC_Mtx));
}

/* The 3x3 part transposed; the translation becomes zero. */
void PSMTXTranspose(const GC_Mtx src, GC_Mtx xPose) {
    GC_Mtx t;
    int i, j;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) {
            t[i][j] = src[j][i];
        }
        t[i][3] = 0.0f;
    }
    memcpy(xPose, t, sizeof(GC_Mtx));
}

/* Returns 0 (and leaves inv alone) when src is singular. */
u32 PSMTXInverse(const GC_Mtx src, GC_Mtx inv) {
    GC_Mtx t;
    f32 det;
    det = src[0][0] * src[1][1] * src[2][2] + src[0][1] * src[1][2] * src[2][0] +
          src[0][2] * src[1][0] * src[2][1] - src[2][0] * src[1][1] * src[0][2] -
          src[1][0] * src[0][1] * src[2][2] - src[0][0] * src[2][1] * src[1][2];
    if (det == 0.0f) {
        return 0;
    }
    det = 1.0f / det;
    t[0][0] = (src[1][1] * src[2][2] - src[2][1] * src[1][2]) * det;
    t[0][1] = -(src[0][1] * src[2][2] - src[2][1] * src[0][2]) * det;
    t[0][2] = (src[0][1] * src[1][2] - src[1][1] * src[0][2]) * det;
    t[1][0] = -(src[1][0] * src[2][2] - src[2][0] * src[1][2]) * det;
    t[1][1] = (src[0][0] * src[2][2] - src[2][0] * src[0][2]) * det;
    t[1][2] = -(src[0][0] * src[1][2] - src[1][0] * src[0][2]) * det;
    t[2][0] = (src[1][0] * src[2][1] - src[2][0] * src[1][1]) * det;
    t[2][1] = -(src[0][0] * src[2][1] - src[2][0] * src[0][1]) * det;
    t[2][2] = (src[0][0] * src[1][1] - src[1][0] * src[0][1]) * det;
    t[0][3] = -t[0][0] * src[0][3] - t[0][1] * src[1][3] - t[0][2] * src[2][3];
    t[1][3] = -t[1][0] * src[0][3] - t[1][1] * src[1][3] - t[1][2] * src[2][3];
    t[2][3] = -t[2][0] * src[0][3] - t[2][1] * src[1][3] - t[2][2] * src[2][3];
    memcpy(inv, t, sizeof(GC_Mtx));
    return 1;
}

void PSMTXRotTrig(GC_Mtx m, char axis, f32 sinA, f32 cosA) {
    PSMTXIdentity(m);
    switch (axis) {
    case 'x':
    case 'X':
        m[1][1] = cosA;
        m[1][2] = -sinA;
        m[2][1] = sinA;
        m[2][2] = cosA;
        break;
    case 'y':
    case 'Y':
        m[0][0] = cosA;
        m[0][2] = sinA;
        m[2][0] = -sinA;
        m[2][2] = cosA;
        break;
    case 'z':
    case 'Z':
        m[0][0] = cosA;
        m[0][1] = -sinA;
        m[1][0] = sinA;
        m[1][1] = cosA;
        break;
    }
}

void PSMTXRotRad(GC_Mtx m, char axis, f32 rad) {
    PSMTXRotTrig(m, axis, sinf(rad), cosf(rad));
}

void __PSMTXRotAxisRadInternal(GC_Mtx m, const Vec *axis, f32 s, f32 c) {
    f32 t = 1.0f - c;
    f32 x = axis->x, y = axis->y, z = axis->z;
    m[0][0] = t * x * x + c;
    m[0][1] = t * x * y - s * z;
    m[0][2] = t * x * z + s * y;
    m[0][3] = 0.0f;
    m[1][0] = t * x * y + s * z;
    m[1][1] = t * y * y + c;
    m[1][2] = t * y * z - s * x;
    m[1][3] = 0.0f;
    m[2][0] = t * x * z - s * y;
    m[2][1] = t * y * z + s * x;
    m[2][2] = t * z * z + c;
    m[2][3] = 0.0f;
}

void PSMTXRotAxisRad(GC_Mtx m, const Vec *axis, f32 rad) {
    Vec n;
    PSVECNormalize(axis, &n);
    __PSMTXRotAxisRadInternal(m, &n, sinf(rad), cosf(rad));
}

void PSMTXTrans(GC_Mtx m, f32 xT, f32 yT, f32 zT) {
    PSMTXIdentity(m);
    m[0][3] = xT;
    m[1][3] = yT;
    m[2][3] = zT;
}

void PSMTXScale(GC_Mtx m, f32 xS, f32 yS, f32 zS) {
    memset(m, 0, sizeof(GC_Mtx));
    m[0][0] = xS;
    m[1][1] = yS;
    m[2][2] = zS;
}

/* q is {x, y, z, w}. */
void PSMTXQuat(GC_Mtx m, const PSQuaternion *quat) {
    const f32 *q = *quat;
    f32 s = 2.0f / (q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    f32 xs = q[0] * s, ys = q[1] * s, zs = q[2] * s;
    f32 wx = q[3] * xs, wy = q[3] * ys, wz = q[3] * zs;
    f32 xx = q[0] * xs, xy = q[0] * ys, xz = q[0] * zs;
    f32 yy = q[1] * ys, yz = q[1] * zs, zz = q[2] * zs;
    m[0][0] = 1.0f - (yy + zz);
    m[0][1] = xy - wz;
    m[0][2] = xz + wy;
    m[0][3] = 0.0f;
    m[1][0] = xy + wz;
    m[1][1] = 1.0f - (xx + zz);
    m[1][2] = yz - wx;
    m[1][3] = 0.0f;
    m[2][0] = xz - wy;
    m[2][1] = yz + wx;
    m[2][2] = 1.0f - (xx + yy);
    m[2][3] = 0.0f;
}

/* ---------------------------------------------------------------------------
 * Vectors
 * ------------------------------------------------------------------------- */

void PSMTXMultVec(const GC_Mtx m, const Vec *src, Vec *dst) {
    Vec v = *src;
    dst->x = m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z + m[0][3];
    dst->y = m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z + m[1][3];
    dst->z = m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z + m[2][3];
}

/* Rotation and scale only: the translation column is left out. */
void PSMTXMultVecSR(const GC_Mtx m, const Vec *src, Vec *dst) {
    Vec v = *src;
    dst->x = m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z;
    dst->y = m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z;
    dst->z = m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z;
}

void PSMTXMultVecArray(const GC_Mtx m, const Vec *srcBase, Vec *dstBase, u32 count) {
    u32 i;
    for (i = 0; i < count; i++) {
        PSMTXMultVec(m, &srcBase[i], &dstBase[i]);
    }
}

void PSMTXMultVecArraySR(const GC_Mtx m, const Vec *srcBase, Vec *dstBase, u32 count) {
    u32 i;
    for (i = 0; i < count; i++) {
        PSMTXMultVecSR(m, &srcBase[i], &dstBase[i]);
    }
}

void PSVECNormalize(const Vec *src, Vec *dst) {
    f32 r = 1.0f / sqrtf(src->x * src->x + src->y * src->y + src->z * src->z);
    dst->x = src->x * r;
    dst->y = src->y * r;
    dst->z = src->z * r;
}

void PSVECCrossProduct(const Vec *a, const Vec *b, Vec *axb) {
    Vec t;
    t.x = a->y * b->z - a->z * b->y;
    t.y = a->z * b->x - a->x * b->z;
    t.z = a->x * b->y - a->y * b->x;
    *axb = t;
}

f32 PSVECDistance(const Vec *a, const Vec *b) {
    f32 dx = a->x - b->x, dy = a->y - b->y, dz = a->z - b->z;
    return sqrtf(dx * dx + dy * dy + dz * dz);
}

/* ---------------------------------------------------------------------------
 * Camera and texture projection (the SDK's C versions)
 * ------------------------------------------------------------------------- */

void C_MTXLookAt(GC_Mtx m, const Vec *camPos, const Vec *camUp, const Vec *target) {
    Vec look, right, up;
    look.x = camPos->x - target->x;
    look.y = camPos->y - target->y;
    look.z = camPos->z - target->z;
    PSVECNormalize(&look, &look);
    PSVECCrossProduct(camUp, &look, &right);
    PSVECNormalize(&right, &right);
    PSVECCrossProduct(&look, &right, &up);
    m[0][0] = right.x;
    m[0][1] = right.y;
    m[0][2] = right.z;
    m[0][3] = -(camPos->x * right.x + camPos->y * right.y + camPos->z * right.z);
    m[1][0] = up.x;
    m[1][1] = up.y;
    m[1][2] = up.z;
    m[1][3] = -(camPos->x * up.x + camPos->y * up.y + camPos->z * up.z);
    m[2][0] = look.x;
    m[2][1] = look.y;
    m[2][2] = look.z;
    m[2][3] = -(camPos->x * look.x + camPos->y * look.y + camPos->z * look.z);
}

void C_MTXLightFrustum(GC_Mtx m, f32 t, f32 b, f32 l, f32 r, f32 n, f32 scaleS, f32 scaleT, f32 transS,
                       f32 transT) {
    f32 tmp = 1.0f / (r - l);
    m[0][0] = scaleS * (2.0f * n * tmp);
    m[0][1] = 0.0f;
    m[0][2] = scaleS * (tmp * (r + l)) - transS;
    m[0][3] = 0.0f;
    tmp = 1.0f / (t - b);
    m[1][0] = 0.0f;
    m[1][1] = scaleT * (2.0f * n * tmp);
    m[1][2] = scaleT * (tmp * (t + b)) - transT;
    m[1][3] = 0.0f;
    m[2][0] = 0.0f;
    m[2][1] = 0.0f;
    m[2][2] = -1.0f;
    m[2][3] = 0.0f;
}

void C_MTXLightPerspective(GC_Mtx m, f32 fovY, f32 aspect, f32 scaleS, f32 scaleT, f32 transS, f32 transT) {
    f32 cot = 1.0f / tanf(0.5f * fovY * 0.017453293f);
    m[0][0] = scaleS * (cot / aspect);
    m[0][1] = 0.0f;
    m[0][2] = -transS;
    m[0][3] = 0.0f;
    m[1][0] = 0.0f;
    m[1][1] = cot * scaleT;
    m[1][2] = -transT;
    m[1][3] = 0.0f;
    m[2][0] = 0.0f;
    m[2][1] = 0.0f;
    m[2][2] = -1.0f;
    m[2][3] = 0.0f;
}
