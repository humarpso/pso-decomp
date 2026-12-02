/* Hardware skinning of weighted Ninja chunk models: see psp_chunk_skin.h and
 * psp_resources/formats/skin.py. */

#include "psp_profile.h"
#include "types.h"
#include <string.h>

#include "pso/render/ChunkModelDraw.h"
#include "pso/render/RenderSbssGlobals.h"
#include "psp_chunk_skin.h"

extern "C" void psp_gx_call_ge_list_skinned(void *block, const f32 (*const *bones)[4]);

#define MAP_MAGIC 0x4E4B5350u /* "PSKN" */
#define CACHE_ENTRY 32

struct SkinMapEntry {
    s32 chunk; /* the strip chunk, from the map */
    s32 block; /* a PspGeList block, from the map */
};

struct SkinMap {
    u32 magic;
    u32 count;
    SkinMapEntry entries[1];
};

s32 psp_chunk_store_bone(void *cache, u32 slot, const f32 *inv_rest) {
    f32 (*m)[4] = *current_matrix;
    f32 *out = (f32 *)((u8 *)cache + 2 * slot * CACHE_ENTRY);
    s32 i, j;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 4; j++) {
            out[i * 4 + j] = m[i][0] * inv_rest[j] + m[i][1] * inv_rest[4 + j] + m[i][2] * inv_rest[8 + j] +
                             (j == 3 ? m[i][3] : 0.0f);
        }
    }
    return (s32)(2 * slot + 2);
}

/* After the polygon list's end chunk, 4-byte aligned. */
const void *psp_chunk_skin_map(const s16 *list) {
    for (;;) {
        u32 type = (u16)*list & 0xFF;
        if (type == 0xFF) {
            const u8 *p = (const u8 *)(list + 1);
            p += (4 - ((uaddr)p & 3)) & 3;
            return *(const u32 *)p == MAP_MAGIC ? p : NULL;
        }
        if (type < 8) {
            list += 1;
        } else if (type < 16) {
            list += 2;
        } else {
            list += 2 + (u16)list[1];
        }
    }
}

s32 psp_chunk_draw_skinned(const void *map_data, const s16 *chunk, const void *cache, s32 textured) {
    const SkinMap *map = (const SkinMap *)map_data;
    const u8 *base = (const u8 *)map;
    u32 i;
    s32 found = 0, draw = 1;
    if (map == NULL) {
        return 0;
    }
    for (i = 0; i < map->count; i++) {
        const u8 *block;
        const f32 (*bones[8])[4];
        u32 n, b;
        if (base + map->entries[i].chunk != (const u8 *)chunk) {
            if (found) {
                break; /* a chunk's blocks are consecutive */
            }
            continue;
        }
        if (!found) {
            found = 1;
            if (textured) {
                if (chunk_render_flags != 0) {
                    if (chunk_render_flags & 1) {
                        if (chunk_render_flags & 0x200) {
                            draw = 0;
                        }
                    } else if ((chunk_render_flags & 2) && (chunk_render_flags & 0x400)) {
                        draw = 0;
                    }
                }
                clear_chunk_strip_blend_flags();
            }
        }
        if (!draw) {
            continue;
        }
        block = base + map->entries[i].block;
        n = block[32];
        for (b = 0; b < n && b < 8; b++) {
            bones[b] = (const f32 (*)[4])((const u8 *)cache + 2 * block[33 + b] * CACHE_ENTRY);
        }
        PSP_PROF_PUSH_FINE("chunk: skinned block");
        psp_gx_call_ge_list_skinned((void *)block, bones);
        PSP_PROF_POP_FINE();
    }
    return found;
}
