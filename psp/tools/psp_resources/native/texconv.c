/* GameCube GX texels and palettes to the PSP's layouts, for the resource
 * converter (formats/texture.py, through ctypes). The PSP layout is
 * psp/src/dolphin/gx_texture_layout.h, which the game's runtime uses too.
 *
 * GameCube textures are stored in tiles (8x8 texels for 4-bit formats, 8x4
 * for 8-bit, 4x4 for 16- and 32-bit; CMPR as 8x8 tiles of four DXT1 blocks),
 * big-endian; RGBA8 tiles hold the AR pairs, then the GB pairs. Mipmap levels
 * follow each other, each padded to whole tiles. */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gx_texture_layout.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

static u16 be16(const u8 *p) { return (u16)(p[0] << 8 | p[1]); }

/* ---------------------------------------------------------------------------
 * Colours
 * ------------------------------------------------------------------------- */

static u8 expand4(unsigned v) { return (u8)(v << 4 | v); }
static u8 expand5(unsigned v) { return (u8)(v << 3 | v >> 2); }

/* A GX 16-bit colour in a given TLUT/texel format, as 8-bit RGBA. */
static void decode16(int gx_format, u16 v, u8 rgba[4]) {
    switch (gx_format) {
    case GXL_IA8: /* alpha in the high byte, intensity in the low */
        rgba[0] = rgba[1] = rgba[2] = (u8)v;
        rgba[3] = (u8)(v >> 8);
        break;
    case GXL_RGB565:
        rgba[0] = expand5((v >> 11) & 31);
        rgba[1] = (u8)(((v >> 5) & 63) << 2 | ((v >> 5) & 63) >> 4);
        rgba[2] = expand5(v & 31);
        rgba[3] = 255;
        break;
    default: /* RGB5A3 */
        if (v & 0x8000) {
            rgba[0] = expand5((v >> 10) & 31);
            rgba[1] = expand5((v >> 5) & 31);
            rgba[2] = expand5(v & 31);
            rgba[3] = 255;
        } else {
            rgba[0] = expand4((v >> 8) & 15);
            rgba[1] = expand4((v >> 4) & 15);
            rgba[2] = expand4(v & 15);
            rgba[3] = (u8)(((v >> 12) & 7) * 255 / 7);
        }
        break;
    }
}

/* Rounds an 8-bit channel to n bits. */
static unsigned round_to(u8 v, int bits) {
    unsigned max = (1u << bits) - 1;
    return (v * max + 127) / 255;
}

static u16 pack4444(const u8 rgba[4]) {
    return (u16)(round_to(rgba[0], 4) | round_to(rgba[1], 4) << 4 | round_to(rgba[2], 4) << 8 |
                 round_to(rgba[3], 4) << 12);
}

static u16 pack5650(const u8 rgba[4]) {
    return (u16)(round_to(rgba[0], 5) | round_to(rgba[1], 6) << 5 | round_to(rgba[2], 5) << 11);
}

static void put16(u8 *p, u16 v) {
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

/* ---------------------------------------------------------------------------
 * GameCube tiles
 * ------------------------------------------------------------------------- */

static void tile_size(int gx_format, unsigned *tw, unsigned *th, unsigned *bytes) {
    switch (gx_format) {
    case GXL_I4:
    case GXL_C4:
    case GXL_CMPR:
        *tw = 8, *th = 8, *bytes = 32;
        break;
    case GXL_I8:
    case GXL_IA4:
    case GXL_C8:
        *tw = 8, *th = 4, *bytes = 32;
        break;
    case GXL_RGBA8:
        *tw = 4, *th = 4, *bytes = 64;
        break;
    default:
        *tw = 4, *th = 4, *bytes = 32;
        break;
    }
}

/* Bytes of one GameCube mipmap level. */
static unsigned gc_level_bytes(int gx_format, unsigned w, unsigned h) {
    unsigned tw, th, tb;
    tile_size(gx_format, &tw, &th, &tb);
    return ((w + tw - 1) / tw) * ((h + th - 1) / th) * tb;
}

/* Copies a linear image (rows of `stride` bytes, height a multiple of 8) into
 * the GE's swizzled layout: blocks of 16 bytes by 8 rows. */
static void swizzle(const u8 *linear, unsigned stride, unsigned rows, u8 *out) {
    unsigned bx, by, r;
    for (by = 0; by < rows / 8; by++) {
        for (bx = 0; bx < stride / 16; bx++) {
            for (r = 0; r < 8; r++) {
                memcpy(out, linear + (by * 8 + r) * stride + bx * 16, 16);
                out += 16;
            }
        }
    }
}

/* The GameCube's 2-bit indices run from the high bits of each row byte, the
 * PSP's from the low bits. */
static u8 reverse_pairs(u8 v) {
    return (u8)((v >> 6) | ((v >> 2) & 0x0C) | ((v << 2) & 0x30) | (v << 6));
}

static void convert_cmpr_level(const u8 *src, unsigned w, unsigned h, const GxlLevel *l, u8 *dst) {
    unsigned bw = (w + 3) / 4, bh = (h + 3) / 4;
    unsigned tiles_x = (w + 7) / 8, tiles_y = (h + 7) / 8;
    unsigned tx, ty, sub;
    for (ty = 0; ty < tiles_y; ty++) {
        for (tx = 0; tx < tiles_x; tx++) {
            for (sub = 0; sub < 4; sub++) {
                const u8 *b = src + ((ty * tiles_x + tx) * 4 + sub) * 8;
                unsigned x = tx * 2 + (sub & 1), y = ty * 2 + (sub >> 1);
                u8 *o;
                int i;
                if (x >= bw || y >= bh) {
                    continue;
                }
                o = dst + (y * (l->bufw / 4) + x) * 8;
                for (i = 0; i < 4; i++) {
                    o[i] = reverse_pairs(b[4 + i]);
                }
                put16(o + 4, be16(b));
                put16(o + 6, be16(b + 2));
            }
        }
    }
}

/* The texel at (x, y) of a tiled GameCube level, for formats up to 16 bits. */
static unsigned gc_texel(int gx_format, const u8 *src, unsigned w, unsigned x, unsigned y) {
    unsigned tw, th, tb, tiles_x, tile, ix, iy, i;
    const u8 *t;
    tile_size(gx_format, &tw, &th, &tb);
    tiles_x = (w + tw - 1) / tw;
    tile = (y / th) * tiles_x + x / tw;
    ix = x % tw;
    iy = y % th;
    t = src + tile * tb;
    i = iy * tw + ix;
    switch (gx_format) {
    case GXL_I4:
    case GXL_C4:
        return (i & 1) ? (t[i / 2] & 15) : (t[i / 2] >> 4);
    case GXL_I8:
    case GXL_IA4:
    case GXL_C8:
        return t[i];
    default:
        return be16(t + i * 2);
    }
}

static void gc_rgba8(const u8 *src, unsigned w, unsigned x, unsigned y, u8 rgba[4]) {
    unsigned tiles_x = (w + 3) / 4;
    const u8 *t = src + ((y / 4) * tiles_x + x / 4) * 64;
    unsigned i = (y % 4) * 4 + x % 4;
    rgba[3] = t[i * 2];
    rgba[0] = t[i * 2 + 1];
    rgba[1] = t[32 + i * 2];
    rgba[2] = t[32 + i * 2 + 1];
}

static int convert_level(int gx_format, const u8 *src, const GxlLevel *l, int bits, u8 *dst) {
    unsigned stride = l->bufw * bits / 8, rows = (l->height + 7) & ~7u;
    unsigned x, y;
    u8 *linear = calloc(1, stride * rows);
    if (linear == NULL) {
        return -1;
    }
    for (y = 0; y < l->height; y++) {
        u8 *row = linear + y * stride;
        for (x = 0; x < l->width; x++) {
            u8 rgba[4];
            switch (gx_format) {
            case GXL_I4:
            case GXL_C4: {
                unsigned v = gc_texel(gx_format, src, l->width, x, y);
                row[x / 2] |= (u8)((x & 1) ? v << 4 : v); /* the PSP's first texel is the low nibble */
                break;
            }
            case GXL_I8:
            case GXL_IA4:
            case GXL_C8:
                row[x] = (u8)gc_texel(gx_format, src, l->width, x, y);
                break;
            case GXL_C14X2:
                put16(row + x * 2, (u16)(gc_texel(gx_format, src, l->width, x, y) & 0x3FFF));
                break;
            case GXL_RGB565:
                decode16(GXL_RGB565, (u16)gc_texel(gx_format, src, l->width, x, y), rgba);
                put16(row + x * 2, pack5650(rgba));
                break;
            case GXL_RGBA8:
                gc_rgba8(src, l->width, x, y, rgba);
                put16(row + x * 2, pack4444(rgba));
                break;
            default: /* IA8, RGB5A3 */
                decode16(gx_format, (u16)gc_texel(gx_format, src, l->width, x, y), rgba);
                put16(row + x * 2, pack4444(rgba));
                break;
            }
        }
    }
    swizzle(linear, stride, rows, dst);
    free(linear);
    return 0;
}

/* ---------------------------------------------------------------------------
 * Halving (the PSP's screen is 480x272: large textures at half their
 * resolution look the same there and take a quarter of the memory)
 * ------------------------------------------------------------------------- */

static void be16_put(u8 *p, u16 v) {
    p[0] = (u8)(v >> 8);
    p[1] = (u8)v;
}

static u16 pack565_gc(const u8 rgba[4]) {
    return (u16)(round_to(rgba[0], 5) << 11 | round_to(rgba[1], 6) << 5 | round_to(rgba[2], 5));
}

static u16 pack5a3_gc(const u8 rgba[4]) {
    if (rgba[3] >= 0xF8) {
        return (u16)(0x8000 | round_to(rgba[0], 5) << 10 | round_to(rgba[1], 5) << 5 | round_to(rgba[2], 5));
    }
    return (u16)(round_to(rgba[3], 3) << 12 | round_to(rgba[0], 4) << 8 | round_to(rgba[1], 4) << 4 |
                 round_to(rgba[2], 4));
}

/* The four colours of a CMPR block from its two endpoints. */
static void cmpr_palette(u16 c0, u16 c1, u8 pal[4][4]) {
    int i;
    decode16(GXL_RGB565, c0, pal[0]);
    decode16(GXL_RGB565, c1, pal[1]);
    for (i = 0; i < 3; i++) {
        if (c0 > c1) {
            pal[2][i] = (u8)((2 * pal[0][i] + pal[1][i]) / 3);
            pal[3][i] = (u8)((pal[0][i] + 2 * pal[1][i]) / 3);
        } else {
            pal[2][i] = (u8)((pal[0][i] + pal[1][i]) / 2);
            pal[3][i] = 0;
        }
    }
    pal[2][3] = 255;
    pal[3][3] = c0 > c1 ? 255 : 0;
}

/* The texel at (x, y) of a level as 8-bit RGBA (not for indexed formats). */
static void gc_rgba(int gx_format, const u8 *src, unsigned w, unsigned x, unsigned y, u8 rgba[4]) {
    switch (gx_format) {
    case GXL_CMPR: {
        unsigned tiles_x = (w + 7) / 8;
        const u8 *b = src + (((y / 8) * tiles_x + x / 8) * 4 + ((y / 4) & 1) * 2 + ((x / 4) & 1)) * 8;
        u8 pal[4][4];
        unsigned idx = (b[4 + (y & 3)] >> (6 - 2 * (x & 3))) & 3;
        cmpr_palette(be16(b), be16(b + 2), pal);
        memcpy(rgba, pal[idx], 4);
        break;
    }
    case GXL_RGBA8:
        gc_rgba8(src, w, x, y, rgba);
        break;
    case GXL_I4:
        rgba[0] = rgba[1] = rgba[2] = rgba[3] = expand4(gc_texel(gx_format, src, w, x, y));
        break;
    case GXL_I8:
        rgba[0] = rgba[1] = rgba[2] = rgba[3] = (u8)gc_texel(gx_format, src, w, x, y);
        break;
    case GXL_IA4: {
        unsigned v = gc_texel(gx_format, src, w, x, y);
        rgba[0] = rgba[1] = rgba[2] = expand4(v & 15);
        rgba[3] = expand4(v >> 4);
        break;
    }
    default: /* IA8, RGB565, RGB5A3 */
        decode16(gx_format, (u16)gc_texel(gx_format, src, w, x, y), rgba);
        break;
    }
}

/* Where texel (x, y) of a tiled level of width w lives: its tile's bytes and
 * its index in the tile. */
static u8 *gc_tile_at(int gx_format, u8 *dst, unsigned w, unsigned x, unsigned y, unsigned *i) {
    unsigned tw, th, tb;
    tile_size(gx_format, &tw, &th, &tb);
    *i = (y % th) * tw + x % tw;
    return dst + ((y / th) * ((w + tw - 1) / tw) + x / tw) * tb;
}

static void gc_put(int gx_format, u8 *dst, unsigned w, unsigned x, unsigned y, unsigned value, const u8 rgba[4]) {
    unsigned i;
    u8 *t = gc_tile_at(gx_format, dst, w, x, y, &i);
    switch (gx_format) {
    case GXL_I4:
    case GXL_C4:
        t[i / 2] |= (u8)((i & 1) ? value & 15 : (value & 15) << 4);
        break;
    case GXL_I8:
    case GXL_IA4:
    case GXL_C8:
        t[i] = (u8)value;
        break;
    case GXL_RGBA8:
        t[i * 2] = rgba[3];
        t[i * 2 + 1] = rgba[0];
        t[32 + i * 2] = rgba[1];
        t[32 + i * 2 + 1] = rgba[2];
        break;
    default: /* 16-bit */
        be16_put(t + i * 2, (u16)value);
        break;
    }
}

static unsigned colour_distance(const u8 *a, const u8 *b) {
    int dr = a[0] - b[0], dg = a[1] - b[1], db = a[2] - b[2];
    return (unsigned)(dr * dr * 3 + dg * dg * 4 + db * db * 2);
}

/* One CMPR block from 16 RGBA texels: endpoints at the colour range's ends
 * (along its widest channel), one-bit alpha when any texel is transparent. */
static void cmpr_encode_block(const u8 px[16][4], u8 *out) {
    int i, lo = -1, hi = -1, axis = 0, transparent = 0;
    unsigned min[3] = {255, 255, 255}, max[3] = {0, 0, 0}, spread = 0;
    u16 c0, c1;
    u8 pal[4][4];
    for (i = 0; i < 16; i++) {
        int c;
        if (px[i][3] < 128) {
            transparent = 1;
            continue;
        }
        for (c = 0; c < 3; c++) {
            if (px[i][c] < min[c]) min[c] = px[i][c];
            if (px[i][c] > max[c]) max[c] = px[i][c];
        }
    }
    for (i = 0; i < 3; i++) {
        if (max[i] >= min[i] && max[i] - min[i] >= spread) {
            spread = max[i] - min[i];
            axis = i;
        }
    }
    for (i = 0; i < 16; i++) {
        if (px[i][3] < 128) {
            continue;
        }
        if (lo < 0 || px[i][axis] < px[lo][axis]) lo = i;
        if (hi < 0 || px[i][axis] > px[hi][axis]) hi = i;
    }
    if (lo < 0) { /* all transparent */
        c0 = 0, c1 = 0;
    } else {
        c0 = pack565_gc(px[hi]);
        c1 = pack565_gc(px[lo]);
    }
    /* c0 > c1 gives four colours, c0 <= c1 three and transparency */
    if (transparent ? c0 > c1 : c0 < c1) {
        u16 t = c0;
        c0 = c1, c1 = t;
    }
    cmpr_palette(c0, c1, pal);
    be16_put(out, c0);
    be16_put(out + 2, c1);
    for (i = 0; i < 16; i++) {
        unsigned best = 0, best_d = ~0u, k, n = transparent || c0 <= c1 ? 3 : 4;
        if (px[i][3] < 128 && (transparent || c0 <= c1)) {
            best = 3;
        } else {
            for (k = 0; k < n; k++) {
                unsigned d = colour_distance(px[i], pal[k]);
                if (d < best_d) best_d = d, best = k;
            }
        }
        if (i % 4 == 0) out[4 + i / 4] = 0;
        out[4 + i / 4] |= (u8)(best << (6 - 2 * (i % 4)));
    }
}

/* Level 0 of a texture (GameCube layout) at half its width and height into
 * dst (GameCube layout too, gc_level_bytes of the new size): colours
 * averaged over 2x2 texels (alpha-weighted), indexed formats point-sampled.
 * Returns 0, or -1 when src is short. */
int texconv_halve(int gx_format, unsigned width, unsigned height, const u8 *src, unsigned src_len, u8 *dst) {
    unsigned nw = width / 2, nh = height / 2, x, y;
    int indexed = gx_format == GXL_C4 || gx_format == GXL_C8 || gx_format == GXL_C14X2;
    u8 *rgba;
    if (gc_level_bytes(gx_format, width, height) > src_len || nw == 0 || nh == 0) {
        return -1;
    }
    memset(dst, 0, gc_level_bytes(gx_format, nw, nh));
    rgba = malloc((size_t)nw * nh * 4);
    if (rgba == NULL) {
        return -1;
    }
    for (y = 0; y < nh; y++) {
        for (x = 0; x < nw; x++) {
            u8 *o = rgba + (y * nw + x) * 4;
            unsigned sum[4] = {0, 0, 0, 0}, k;
            if (indexed) {
                gc_put(gx_format, dst, nw, x, y, gc_texel(gx_format, src, width, x * 2, y * 2), o);
                continue;
            }
            for (k = 0; k < 4; k++) {
                u8 t[4];
                gc_rgba(gx_format, src, width, x * 2 + (k & 1), y * 2 + (k >> 1), t);
                sum[0] += t[0] * (t[3] + 1u);
                sum[1] += t[1] * (t[3] + 1u);
                sum[2] += t[2] * (t[3] + 1u);
                sum[3] += t[3];
            }
            for (k = 0; k < 3; k++) {
                o[k] = (u8)((sum[k] + (sum[3] + 4) / 2) / (sum[3] + 4));
            }
            o[3] = (u8)((sum[3] + 2) / 4);
            switch (gx_format) {
            case GXL_CMPR:
                break;
            case GXL_I4:
            case GXL_I8:
                gc_put(gx_format, dst, nw, x, y, gx_format == GXL_I4 ? o[0] >> 4 : o[0], o);
                break;
            case GXL_IA4:
                gc_put(gx_format, dst, nw, x, y, (o[3] >> 4) << 4 | o[0] >> 4, o);
                break;
            case GXL_IA8:
                gc_put(gx_format, dst, nw, x, y, (unsigned)o[3] << 8 | o[0], o);
                break;
            case GXL_RGB565:
                gc_put(gx_format, dst, nw, x, y, pack565_gc(o), o);
                break;
            case GXL_RGBA8:
                gc_put(gx_format, dst, nw, x, y, 0, o);
                break;
            default:
                gc_put(gx_format, dst, nw, x, y, pack5a3_gc(o), o);
                break;
            }
        }
    }
    if (gx_format == GXL_CMPR) {
        unsigned bx, by, tiles_x = (nw + 7) / 8;
        for (by = 0; by < (nh + 3) / 4; by++) {
            for (bx = 0; bx < (nw + 3) / 4; bx++) {
                u8 px[16][4];
                int i;
                for (i = 0; i < 16; i++) {
                    unsigned sx = bx * 4 + i % 4, sy = by * 4 + i / 4;
                    if (sx >= nw) sx = nw - 1;
                    if (sy >= nh) sy = nh - 1;
                    memcpy(px[i], rgba + (sy * nw + sx) * 4, 4);
                }
                cmpr_encode_block((const u8(*)[4])px,
                                  dst + (((by / 2) * tiles_x + bx / 2) * 4 + (by & 1) * 2 + (bx & 1)) * 8);
            }
        }
    }
    free(rgba);
    return 0;
}

/* ---------------------------------------------------------------------------
 * Entry points
 * ------------------------------------------------------------------------- */

/* The PSP layout's size, for the converter to allocate. */
unsigned texconv_size(int gx_format, unsigned width, unsigned height, int levels) {
    GxlLayout layout;
    gxl_layout(gx_format, width, height, levels, &layout);
    return layout.total;
}

/* The bytes the GameCube data of `levels` levels takes. */
unsigned texconv_gc_size(int gx_format, unsigned width, unsigned height, int levels) {
    unsigned total = 0;
    int i;
    for (i = 0; i < levels; i++) {
        unsigned w = width >> i, h = height >> i;
        total += gc_level_bytes(gx_format, w ? w : 1, h ? h : 1);
    }
    return total;
}

/* Converts `levels` levels from src (GameCube) into dst (PSP, texconv_size
 * bytes). Returns 0, or -1 when src is short. */
int texconv_convert(int gx_format, unsigned width, unsigned height, int levels, const u8 *src, unsigned src_len,
                    u8 *dst) {
    GxlLayout layout;
    int i;
    gxl_layout(gx_format, width, height, levels, &layout);
    if (texconv_gc_size(gx_format, width, height, layout.levels) > src_len) {
        return -1;
    }
    memset(dst, 0, layout.total);
    for (i = 0; i < layout.levels; i++) {
        const GxlLevel *l = &layout.level[i];
        if (layout.psm == PSPL_DXT1) {
            convert_cmpr_level(src, l->width, l->height, l, dst + l->offset);
        } else if (convert_level(gx_format, src, l, layout.bits, dst + l->offset) < 0) {
            return -1;
        }
        src += gc_level_bytes(gx_format, l->width, l->height);
    }
    return 0;
}

/* Converts a TLUT of `count` big-endian entries in place to the PSP's CLUT
 * format: 5650 for GX_TL_RGB565 (1), 4444 for GX_TL_IA8 (0) and GX_TL_RGB5A3 (2). */
void texconv_palette(int tlut_format, u8 *entries, unsigned count) {
    static const int gx_of_tlut[3] = {GXL_IA8, GXL_RGB565, GXL_RGB5A3};
    unsigned i;
    int gx = gx_of_tlut[tlut_format < 3 ? tlut_format : 2];
    for (i = 0; i < count; i++) {
        u8 rgba[4];
        decode16(gx, be16(entries + i * 2), rgba);
        put16(entries + i * 2, gx == GXL_RGB565 ? pack5650(rgba) : pack4444(rgba));
    }
}

/* Decodes level 0 of a GameCube texture (not a palette format) to RGBA8,
 * width * height * 4 bytes, rows top to bottom. Returns 0, or -1 when src is
 * short. */
int texconv_gc_rgba(int gx_format, unsigned width, unsigned height, const u8 *src, unsigned src_len, u8 *dst) {
    unsigned x, y;
    if (gc_level_bytes(gx_format, width, height) > src_len) {
        return -1;
    }
    for (y = 0; y < height; y++) {
        for (x = 0; x < width; x++) {
            gc_rgba(gx_format, src, width, x, y, dst + (y * width + x) * 4);
        }
    }
    return 0;
}
