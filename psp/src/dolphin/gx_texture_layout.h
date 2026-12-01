/* The layout of a GX texture's texels on the PSP, shared by the PSP runtime
 * (gx_texture.c: GXGetTexBufferSize, binding) and the resource converter's
 * texture helper (psp/tools/psp_resources/native/texconv.c), so the two
 * cannot disagree. Plain C, no PSP or Dolphin headers.
 *
 * Every GX texture format has one PSP layout:
 *
 *   GX format        PSP format          notes
 *   I4, C4           T4 (4-bit index)    I4 through a grey palette
 *   I8, IA4, C8      T8 (8-bit index)    I8/IA4 through fixed palettes
 *   C14X2            T16 (16-bit index)
 *   IA8, RGB5A3,     4444                RGBA8 at half the GameCube's size
 *   RGBA8
 *   RGB565           5650
 *   CMPR             DXT1                the GameCube's DXT1, re-laid out
 *
 * Each mipmap level is stored after the previous one, starting on a 16-byte
 * boundary. Uncompressed levels are swizzled (the GE's fast layout: blocks of
 * 16 bytes by 8 rows, left to right, top to bottom), with rows padded to 16
 * bytes and the height padded to 8 rows. DXT1 levels are 4x4 blocks of 8
 * bytes, row-major. At most 8 levels, the GE's limit. */

#ifndef PSP_GX_TEXTURE_LAYOUT_H
#define PSP_GX_TEXTURE_LAYOUT_H

/* GX texture formats (GXTexFmt / GXCITexFmt). */
enum {
    GXL_I4 = 0x0,
    GXL_I8 = 0x1,
    GXL_IA4 = 0x2,
    GXL_IA8 = 0x3,
    GXL_RGB565 = 0x4,
    GXL_RGB5A3 = 0x5,
    GXL_RGBA8 = 0x6,
    GXL_C4 = 0x8,
    GXL_C8 = 0x9,
    GXL_C14X2 = 0xA,
    GXL_CMPR = 0xE,
};

/* PSP texel formats (the GE's numbering, GU_PSM_*). */
enum {
    PSPL_5650 = 0,
    PSPL_5551 = 1,
    PSPL_4444 = 2,
    PSPL_8888 = 3,
    PSPL_T4 = 4,
    PSPL_T8 = 5,
    PSPL_T16 = 6,
    PSPL_T32 = 7,
    PSPL_DXT1 = 8,
};

#define GXL_MAX_LEVELS 8

typedef struct {
    unsigned offset; /* from the start of the texture's data */
    unsigned bytes;
    unsigned bufw;   /* row length in texels, as sceGuTexImage takes it */
    unsigned width, height;
} GxlLevel;

typedef struct {
    int psm;          /* PSPL_* */
    int bits;         /* per texel */
    int swizzled;
    int levels;
    unsigned total;   /* bytes of all levels */
    GxlLevel level[GXL_MAX_LEVELS];
} GxlLayout;

static inline int gxl_psm(int gx_format) {
    switch (gx_format) {
    case GXL_I4:
    case GXL_C4:
        return PSPL_T4;
    case GXL_I8:
    case GXL_IA4:
    case GXL_C8:
        return PSPL_T8;
    case GXL_C14X2:
        return PSPL_T16;
    case GXL_RGB565:
        return PSPL_5650;
    case GXL_CMPR:
        return PSPL_DXT1;
    default: /* IA8, RGB5A3, RGBA8 */
        return PSPL_4444;
    }
}

static inline int gxl_bits(int psm) {
    switch (psm) {
    case PSPL_T4:
    case PSPL_DXT1:
        return 4;
    case PSPL_T8:
        return 8;
    case PSPL_8888:
    case PSPL_T32:
        return 32;
    default:
        return 16;
    }
}

/* levels: how many mipmap levels the texture has (1 without mipmaps); the
 * chain stops at 1x1 and at GXL_MAX_LEVELS. */
static inline void gxl_layout(int gx_format, unsigned width, unsigned height, int levels, GxlLayout *out) {
    unsigned offset = 0;
    int i;
    out->psm = gxl_psm(gx_format);
    out->bits = gxl_bits(out->psm);
    out->swizzled = out->psm != PSPL_DXT1;
    if (levels < 1) {
        levels = 1;
    }
    if (levels > GXL_MAX_LEVELS) {
        levels = GXL_MAX_LEVELS;
    }
    for (i = 0; i < levels; i++) {
        unsigned w = width >> i, h = height >> i;
        GxlLevel *l = &out->level[i];
        if (w == 0) {
            w = 1;
        }
        if (h == 0) {
            h = 1;
        }
        l->width = w;
        l->height = h;
        l->offset = offset;
        if (out->psm == PSPL_DXT1) {
            unsigned bw = (w + 3) / 4, bh = (h + 3) / 4;
            l->bufw = bw * 4;
            l->bytes = bw * bh * 8;
        } else {
            unsigned stride = ((w * out->bits + 7) / 8 + 15) & ~15u;
            l->bufw = stride * 8 / out->bits;
            l->bytes = stride * ((h + 7) & ~7u);
        }
        offset += (l->bytes + 15) & ~15u;
        if (w == 1 && h == 1) {
            i++;
            break;
        }
    }
    out->levels = i;
    out->total = offset;
}

/* The number of levels of a full mipmap chain (down to 1x1), capped. */
static inline int gxl_full_chain(unsigned width, unsigned height) {
    int n = 1;
    while ((width > 1 || height > 1) && n < GXL_MAX_LEVELS) {
        width = width > 1 ? width >> 1 : 1;
        height = height > 1 ? height >> 1 : 1;
        n++;
    }
    return n;
}

#endif
