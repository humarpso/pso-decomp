/* Dolphin SDK GX on the PSP: the state the game sets and reads back, and the
 * calculations GX does on the CPU. Drawing (through pspGu) builds on this. */

#include <string.h>

#include <dolphin/gx.h>

/* The FIFO the game hands to GXInit; GX commands do not go through it here. */
static GXFifoObj fifo;

static f32 viewport[6] = {0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 1.0f};
/* GXGetProjectionv's layout: type, then the six coefficients GX keeps. */
static f32 projection[7];
static GXTlutRegionCallback tlut_region_callback;

GXFifoObj *GXInit(void *base, u32 size) {
    (void)base;
    (void)size;
    memset(&fifo, 0, sizeof(fifo));
    return &fifo;
}

/* ---------------------------------------------------------------------------
 * Transform state
 * ------------------------------------------------------------------------- */

void GXSetViewport(f32 left, f32 top, f32 wd, f32 ht, f32 nearz, f32 farz) {
    viewport[0] = left;
    viewport[1] = top;
    viewport[2] = wd;
    viewport[3] = ht;
    viewport[4] = nearz;
    viewport[5] = farz;
}

/* The field offset only matters on an interlaced display. */
void GXSetViewportJitter(f32 left, f32 top, f32 wd, f32 ht, f32 nearz, f32 farz, u32 field) {
    (void)field;
    GXSetViewport(left, top, wd, ht, nearz, farz);
}

void GXGetViewportv(f32 *vp) {
    memcpy(vp, viewport, sizeof(viewport));
}

void GXSetProjection(f32 mtx[4][4], GXProjectionType type) {
    projection[0] = (f32)type;
    projection[1] = mtx[0][0];
    projection[3] = mtx[1][1];
    projection[5] = mtx[2][2];
    projection[6] = mtx[2][3];
    if (type == GX_PERSPECTIVE) {
        projection[2] = mtx[0][2];
        projection[4] = mtx[1][2];
    } else {
        projection[2] = mtx[0][3];
        projection[4] = mtx[1][3];
    }
}

void GXGetProjectionv(f32 *p) {
    memcpy(p, projection, sizeof(projection));
}

/* Where a model-space point lands in the viewport (the SDK's GXProject). */
void GXProject(f32 x, f32 y, f32 z, f32 mtx[3][4], f32 *pm, f32 *vp, f32 *sx, f32 *sy, f32 *sz) {
    f32 ex = mtx[0][0] * x + mtx[0][1] * y + mtx[0][2] * z + mtx[0][3];
    f32 ey = mtx[1][0] * x + mtx[1][1] * y + mtx[1][2] * z + mtx[1][3];
    f32 ez = mtx[2][0] * x + mtx[2][1] * y + mtx[2][2] * z + mtx[2][3];
    f32 xc, yc, zc, wc;
    if (pm[0] == (f32)GX_PERSPECTIVE) {
        xc = ex * pm[1] + ez * pm[2];
        yc = ey * pm[3] + ez * pm[4];
        zc = pm[6] + ez * pm[5];
        wc = 1.0f / -ez;
    } else {
        xc = ex * pm[1] + pm[2];
        yc = ey * pm[3] + pm[4];
        zc = ez * pm[5] + pm[6];
        wc = 1.0f;
    }
    *sx = vp[2] / 2.0f + vp[0] + wc * xc * vp[2] / 2.0f;
    *sy = vp[3] / 2.0f + vp[1] - wc * yc * vp[3] / 2.0f;
    *sz = vp[5] + wc * zc * (vp[5] - vp[4]);
}

/* ---------------------------------------------------------------------------
 * Frame buffer copies
 * ------------------------------------------------------------------------- */

f32 GXGetYScaleFactor(u16 efbHeight, u16 xfbHeight) {
    return (f32)xfbHeight / (f32)efbHeight;
}

/* The number of lines the copy writes. */
u32 GXSetDispCopyYScale(f32 vscale) {
    return (u32)(480.0f * vscale);
}

/* ---------------------------------------------------------------------------
 * Textures
 * ------------------------------------------------------------------------- */

/* The bytes a texture takes in GX's tiled layout: 32-byte tiles of 8x8 texels
 * (4-bit formats), 8x4 (8-bit) or 4x4 (16-bit), and 4x4 tiles of 64 bytes
 * for RGBA8. With mipmaps, every level down to max_lod. */
u32 GXGetTexBufferSize(u16 width, u16 height, u32 format, GXBool mipmap, u8 max_lod) {
    u32 shift_w, shift_h, tile_bytes = 32, size = 0, levels, i;
    u32 w = width, h = height;
    switch (format) {
    case GX_TF_I4:
    case GX_TF_C4:
    case GX_TF_CMPR:
        shift_w = 3;
        shift_h = 3;
        break;
    case GX_TF_I8:
    case GX_TF_IA4:
    case GX_TF_C8:
        shift_w = 3;
        shift_h = 2;
        break;
    case GX_TF_RGBA8:
        shift_w = 2;
        shift_h = 2;
        tile_bytes = 64;
        break;
    default:
        shift_w = 2;
        shift_h = 2;
        break;
    }
    levels = mipmap ? max_lod : 1;
    for (i = 0; i < levels; i++) {
        size += ((w + (1u << shift_w) - 1) >> shift_w) * ((h + (1u << shift_h) - 1) >> shift_h) * tile_bytes;
        if (w == 1 && h == 1) {
            break;
        }
        w = w > 1 ? w >> 1 : 1;
        h = h > 1 ? h >> 1 : 1;
    }
    return size;
}

GXTlutRegionCallback GXSetTlutRegionCallback(GXTlutRegionCallback f) {
    GXTlutRegionCallback previous = tlut_region_callback;
    tlut_region_callback = f;
    return previous;
}
