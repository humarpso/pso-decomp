/* GameCube GVR textures converted while the game runs, for the few that do
 * not come from the disc: quests carry them inside their scripts (the sign
 * board image, qst_op_call_image_data), and quests also arrive from servers,
 * so they cannot be converted offline. Everything else is converted by the
 * resource converter; this is formats/texture.py's convert_chunks in C, over
 * the same texel code (native/texconv.c) and layout (gx_texture_layout.h).
 *
 * The chunk stream: GBIX/GCIX (a big-endian global index), GVRT (big-endian
 * format word, width and height, then GX texels), GVPL (a palette); chunk
 * tags and sizes are little-endian. The result has the same chunks with the
 * PSP's texels and every field little-endian. */

#include <string.h>

/* texconv.c defines its own u8/u16/u32 (from stdint.h); the game's come from
 * types.h, which psp_compat.h brings in. */
#define u8 texconv_u8
#define u16 texconv_u16
#define u32 texconv_u32
#include "../../tools/psp_resources/native/texconv.c"
#undef u8
#undef u16
#undef u32

#define MAX_CHAIN 8

static u32 le32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

static void put_le32(u8 *p, u32 v) {
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
    p[2] = (u8)(v >> 16);
    p[3] = (u8)(v >> 24);
}

static int full_chain(unsigned w, unsigned h) {
    int n = 1;
    while ((w > 1 || h > 1) && n < MAX_CHAIN) {
        w = w > 1 ? w >> 1 : 1;
        h = h > 1 ? h >> 1 : 1;
        n++;
    }
    return n;
}

/* Converts the stream into dst when it is not NULL; returns the bytes the
 * result takes, or 0 when the data is not a texture this can convert. */
static u32 convert(const u8 *src, u32 len, u8 *dst) {
    u32 pos = 0, out = 0;
    while (pos + 8 <= len) {
        const u8 *tag = src + pos;
        u32 size = le32(src + pos + 4);
        const u8 *body = src + pos + 8;
        u32 new_size = size;
        if (pos + 8 + size > len) {
            return 0;
        }
        if (memcmp(tag, "GVRT", 4) == 0) {
            u32 fmt_word;
            unsigned w, h;
            int format, levels;
            if (size < 8) {
                return 0;
            }
            fmt_word = be32(body);
            w = be16(body + 4);
            h = be16(body + 6);
            format = (int)(fmt_word & 0xFF);
            levels = (fmt_word & 0x100) ? full_chain(w, h) : 1;
            new_size = 8 + texconv_size(format, w, h, levels);
            if (dst != NULL) {
                memcpy(dst + out, tag, 4);
                put_le32(dst + out + 4, new_size);
                put_le32(dst + out + 8, fmt_word);
                dst[out + 12] = (u8)w;
                dst[out + 13] = (u8)(w >> 8);
                dst[out + 14] = (u8)h;
                dst[out + 15] = (u8)(h >> 8);
                if (texconv_convert(format, w, h, levels, body + 8, size - 8, dst + out + 16) != 0) {
                    return 0;
                }
            }
        } else if (memcmp(tag, "GVPL", 4) == 0) {
            unsigned fmt, count;
            if (size < 8) {
                return 0;
            }
            fmt = be16(body);
            count = be16(body + 6);
            if (8 + count * 2 > size) {
                return 0;
            }
            if (dst != NULL) {
                u8 *b = dst + out + 8;
                memcpy(dst + out, tag, 4);
                put_le32(dst + out + 4, size);
                memcpy(b, body, size);
                b[0] = (u8)fmt;
                b[1] = (u8)(fmt >> 8);
                b[2] = body[3];
                b[3] = body[2];
                b[4] = body[5];
                b[5] = body[4];
                b[6] = (u8)count;
                b[7] = (u8)(count >> 8);
                texconv_palette((int)fmt, b + 8, count);
            }
        } else if (tag[0] == 0 || tag[0] >= 0x80) {
            /* padding after the last chunk: kept as it is */
            if (dst != NULL) {
                memcpy(dst + out, src + pos, len - pos);
            }
            return out + (len - pos);
        } else {
            if (dst != NULL) {
                memcpy(dst + out, src + pos, 8 + size);
                if ((memcmp(tag, "GBIX", 4) == 0 || memcmp(tag, "GCIX", 4) == 0) && size >= 4) {
                    put_le32(dst + out + 8, be32(body));
                }
            }
        }
        out += 8 + new_size;
        pos += 8 + size;
    }
    return out;
}

u32 psp_gv_texture_size(const void *src, u32 len) { return convert((const u8 *)src, len, NULL); }

int psp_gv_texture_convert(const void *src, u32 len, void *dst) {
    return convert((const u8 *)src, len, (u8 *)dst) != 0 ? 0 : -1;
}
