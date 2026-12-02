/* Dolphin SDK GX textures on the PSP. The game's textures arrive already in
 * the PSP's layouts (psp/tools/psp_resources/formats/texture.py, layout in
 * gx_texture_layout.h): GXGetTexBufferSize gives the game those sizes, so it
 * allocates and copies the converted texels exactly, and GXLoadTexObj points
 * the GE at them. Palettes (TLUTs) are converted the same way: GX_TL_RGB565
 * entries are 5650, GX_TL_IA8 and GX_TL_RGB5A3 entries 4444.
 *
 * The GE has one texture unit: the drawing code binds the map the first TEV
 * stage reads (psp_gx_bind_texture) when it draws. */

#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include <pspgu.h>
#include <psputils.h>

#include <dolphin/gx.h>
#include <dolphin/os.h>

#include "gx_internal.h"
#include "gx_texture_layout.h"

#define MAX_TLUTS 128
#define MAX_MAPS 8

/* What a GXTexObj (32 bytes the game allocates) holds here. */
typedef struct {
    void *image;
    u16 width, height;
    u8 format;   /* GX texture format */
    u8 wrap_s, wrap_t;
    u8 levels;   /* mipmap levels in the data */
    u8 min_filter, mag_filter;
    u8 indexed;
    u8 pad;
    u32 tlut_name;
    f32 lod_bias;
} PspTexObj;

/* What a GXTlutObj (12 bytes) holds here. */
typedef struct {
    void *entries;
    u16 format; /* GX TLUT format */
    u16 count;
} PspTlutObj;

static PspTlutObj tluts[MAX_TLUTS];
static int bound_valid;
static PspTexObj maps[MAX_MAPS];

/* The fixed palettes of the formats that are not indexed on the GameCube:
 * I4 and I8 as grey (intensity in every channel), IA4 as 4444 (intensity in
 * the colour, alpha in the top bits). */
static u32 grey16[16] __attribute__((aligned(16)));
static u32 grey256[256] __attribute__((aligned(16)));
static u16 ia4_palette[256] __attribute__((aligned(16)));
static int palettes_ready;

static void init_palettes(void) {
    int i;
    for (i = 0; i < 16; i++) {
        u32 v = (u32)(i * 17);
        grey16[i] = v | v << 8 | v << 16 | v << 24;
    }
    for (i = 0; i < 256; i++) {
        u32 v = (u32)i;
        u16 intensity = (u16)(i & 0xF), alpha = (u16)(i >> 4);
        grey256[i] = v | v << 8 | v << 16 | v << 24;
        ia4_palette[i] = (u16)(intensity | intensity << 4 | intensity << 8 | alpha << 12);
    }
    sceKernelDcacheWritebackRange(grey16, sizeof(grey16));
    sceKernelDcacheWritebackRange(grey256, sizeof(grey256));
    sceKernelDcacheWritebackRange(ia4_palette, sizeof(ia4_palette));
    palettes_ready = 1;
}

static PspTexObj *tex(GXTexObj *obj) {
    return (PspTexObj *)obj;
}

/* ---------------------------------------------------------------------------
 * Sizes
 * ------------------------------------------------------------------------- */

static int level_count(u16 width, u16 height, GXBool mipmap, u8 max_lod) {
    int levels;
    if (!mipmap) {
        return 1;
    }
    levels = gxl_full_chain(width, height);
    if (max_lod >= 1 && max_lod < levels) {
        levels = max_lod;
    }
    return levels;
}

/* The bytes the texture's texels take in its PSP layout. */
u32 GXGetTexBufferSize(u16 width, u16 height, u32 format, GXBool mipmap, u8 max_lod) {
    GxlLayout layout;
    gxl_layout((int)format, width, height, level_count(width, height, mipmap, max_lod), &layout);
    return layout.total;
}

/* ---------------------------------------------------------------------------
 * Texture objects
 * ------------------------------------------------------------------------- */

void GXInitTexObj(GXTexObj *obj, void *image_ptr, u16 width, u16 height, GXTexFmt format, GXTexWrapMode wrap_s,
                  GXTexWrapMode wrap_t, u8 mipmap) {
    PspTexObj *t = tex(obj);
    memset(t, 0, sizeof(*t));
    t->image = image_ptr;
    t->width = width;
    t->height = height;
    t->format = (u8)format;
    t->wrap_s = (u8)wrap_s;
    t->wrap_t = (u8)wrap_t;
    t->levels = (u8)level_count(width, height, mipmap, 100);
    t->min_filter = mipmap ? GX_LIN_MIP_LIN : GX_LINEAR;
    t->mag_filter = GX_LINEAR;
    t->tlut_name = 0xFFFFFFFF;
}

void GXInitTexObjCI(GXTexObj *obj, void *image_ptr, u16 width, u16 height, GXCITexFmt format, GXTexWrapMode wrap_s,
                    GXTexWrapMode wrap_t, u8 mipmap, u32 tlut_name) {
    GXInitTexObj(obj, image_ptr, width, height, (GXTexFmt)format, wrap_s, wrap_t, mipmap);
    tex(obj)->indexed = 1;
    tex(obj)->tlut_name = tlut_name;
}

void GXInitTexObjLOD(GXTexObj *obj, GXTexFilter min_filt, GXTexFilter mag_filt, f32 min_lod, f32 max_lod,
                     f32 lod_bias, GXBool bias_clamp, GXBool do_edge_lod, GXAnisotropy max_aniso) {
    PspTexObj *t = tex(obj);
    (void)min_lod;
    (void)bias_clamp;
    (void)do_edge_lod;
    (void)max_aniso;
    t->min_filter = (u8)min_filt;
    t->mag_filter = (u8)mag_filt;
    t->lod_bias = lod_bias;
    if (max_lod >= 0.0f && (int)max_lod + 1 < t->levels) {
        t->levels = (u8)((int)max_lod + 1);
    }
}

void GXInitTlutObj(GXTlutObj *tlut_obj, void *lut, GXTlutFmt fmt, u16 n_entries) {
    PspTlutObj *t = (PspTlutObj *)tlut_obj;
    t->entries = lut;
    t->format = (u16)fmt;
    t->count = n_entries;
}

/* GXLoadTlut copies the palette into texture memory, as the GameCube does:
 * the game loads palettes from buffers it reuses at once (load_hud_palette_
 * textures loads ten through one temporary buffer). Each TLUT name keeps its
 * own copy; palettes of up to 256 entries use the fixed slots. */
#define TLUT_SLOT_ENTRIES 256
static u16 tlut_memory[MAX_TLUTS][TLUT_SLOT_ENTRIES] __attribute__((aligned(16)));
static u16 *tlut_big[MAX_TLUTS];
static u32 tlut_version[MAX_TLUTS];
static u32 tlut_big_entries[MAX_TLUTS];
static u32 tlut_hash[MAX_TLUTS], tlut_loaded_idx[MAX_TLUTS];
static u32 hash_tlut(u32 slot);
static void watch_image(const PspTexObj *t);

void GXLoadTlut(GXTlutObj *obj, u32 idx) {
    const PspTlutObj *src = (const PspTlutObj *)obj;
    u32 slot = idx % MAX_TLUTS;
    psp_gx_flush_batch();
    tlut_version[slot]++;
    u32 count = src->count ? src->count : TLUT_SLOT_ENTRIES;
    u16 *dst = tlut_memory[slot];
    tluts[slot] = *src;
    if (src->entries == NULL) {
        return;
    }
    if (count > TLUT_SLOT_ENTRIES) {
        if (tlut_big_entries[slot] < count) {
            free(tlut_big[slot]);
            tlut_big[slot] = (u16 *)memalign(16, count * 2);
            tlut_big_entries[slot] = tlut_big[slot] != NULL ? count : 0;
        }
        if (tlut_big[slot] == NULL) {
            tluts[slot].entries = NULL;
            return;
        }
        dst = tlut_big[slot];
    }
    memcpy(dst, src->entries, count * 2);
    sceKernelDcacheWritebackRange(dst, (count * 2 + 63) & ~63u);
    tluts[slot].entries = dst;
    tluts[slot].count = (u16)count;
    bound_valid = 0;
    tlut_hash[slot] = hash_tlut(slot);
    tlut_loaded_idx[slot] = idx;
}

/* ---------------------------------------------------------------------------
 * Memory watch (diagnostic): palettes and indexed textures that change
 * without the game loading them again.
 * ------------------------------------------------------------------------- */

static u32 hash_bytes(const void *p, u32 bytes, u32 h) {
    const u32 *w = (const u32 *)p;
    u32 i;
    for (i = 0; i < bytes / 4; i++) {
        h = (h ^ w[i]) * 16777619u;
    }
    return h;
}

static u32 hash_tlut(u32 slot) {
    const PspTlutObj *t = &tluts[slot];
    u32 h = hash_bytes(t, sizeof(*t), 2166136261u);
    if (t->entries != NULL) {
        h = hash_bytes(t->entries, (u32)t->count * 2, h);
    }
    return h;
}

#define WATCHED_IMAGES 48
#define WATCH_BYTES 4096
static struct {
    const void *image;
    u32 bytes, hash;
    u16 tlut;
} watched[WATCHED_IMAGES];

static void watch_image(const PspTexObj *t) {
    int i, free_slot = -1;
    for (i = 0; i < WATCHED_IMAGES; i++) {
        if (watched[i].image == t->image) {
            return;
        }
        if (watched[i].image == NULL && free_slot < 0) {
            free_slot = i;
        }
    }
    if (free_slot >= 0) {
        watched[free_slot].image = t->image;
        u32 bytes = (u32)t->width * t->height / (t->format == GX_TF_C4 ? 2 : 1);
        bytes = bytes < WATCH_BYTES ? bytes & ~3u : WATCH_BYTES;
        watched[free_slot].bytes = bytes;
        watched[free_slot].hash = hash_bytes(t->image, bytes, 2166136261u);
        watched[free_slot].tlut = (u16)t->tlut_name;
    }
}

void psp_gx_watch_memory(void) {
    static int reports;
    u32 slot;
    int i;
    for (slot = 0; slot < MAX_TLUTS && reports < 16; slot++) {
        if (tlut_hash[slot] != 0 && hash_tlut(slot) != tlut_hash[slot]) {
            const u16 *e = (const u16 *)tluts[slot].entries;
            OSReport("watch: TLUT %u (slot %u, %u entries at %p) changed without GXLoadTlut; first entries %04x %04x "
                     "%04x %04x\n",
                     (unsigned)tlut_loaded_idx[slot], (unsigned)slot, (unsigned)tluts[slot].count, e,
                     e ? e[0] : 0, e ? e[1] : 0, e ? e[2] : 0, e ? e[3] : 0);
            tlut_hash[slot] = hash_tlut(slot);
            reports++;
        }
    }
    for (i = 0; i < WATCHED_IMAGES && reports < 16; i++) {
        if (watched[i].image != NULL &&
            hash_bytes(watched[i].image, watched[i].bytes, 2166136261u) != watched[i].hash) {
            OSReport("watch: indexed texture %p (TLUT %u) changed\n", watched[i].image,
                     (unsigned)watched[i].tlut);
            watched[i].hash = hash_bytes(watched[i].image, watched[i].bytes, 2166136261u);
            reports++;
        }
    }
}

/* Texels and palettes come through DCFlushRange, as on the GameCube; the GE
 * also caches textures, which this empties. */
void GXInvalidateTexAll(void) {
    psp_gx_flush_batch();
    sceGuTexFlush();
    bound_valid = 0;
}

/* ---------------------------------------------------------------------------
 * Binding
 * ------------------------------------------------------------------------- */

static int psp_filter(u8 filter) {
    switch (filter) {
    case GX_NEAR:
        return GU_NEAREST;
    case GX_LINEAR:
        return GU_LINEAR;
    case GX_NEAR_MIP_NEAR:
        return GU_NEAREST_MIPMAP_NEAREST;
    case GX_LIN_MIP_NEAR:
        return GU_LINEAR_MIPMAP_NEAREST;
    case GX_NEAR_MIP_LIN:
        return GU_NEAREST_MIPMAP_LINEAR;
    default:
        return GU_LINEAR_MIPMAP_LINEAR;
    }
}

/* The GE has no mirrored repeat. */
static int psp_wrap(u8 wrap) {
    return wrap == GX_CLAMP ? GU_CLAMP : GU_REPEAT;
}

/* The GE reads a palette when it reaches the CLUT load, which on a real PSP
 * is some time after the CPU queued it: pspgu hands each draw to the GE at
 * once (sceGeListUpdateStallAddr) and the GE runs behind the CPU. GXLoadTlut
 * reuses one buffer per TLUT name, so a later load into the same name (the
 * area's sections, the HUD's banks) would change what earlier, still queued
 * draws read: wrong colours and lost transparency on hardware, never in
 * PPSSPP, which runs each draw as it is queued. So the GE reads palettes from
 * copies that last the frame (the frame ends with the GE done), made once
 * per palette change. */
#define CLUT_RING_BYTES (64u << 10)
static u8 clut_ring[CLUT_RING_BYTES] __attribute__((aligned(64)));
static u32 clut_ring_used, clut_ring_epoch;
static const void *clut_copy[MAX_TLUTS];
static u32 clut_copy_version[MAX_TLUTS], clut_copy_epoch[MAX_TLUTS];

static void ring_check_list(void) {
    if (clut_ring_epoch != psp_gx_state_epoch) {
        /* A new list: the GE has finished the old one (GXCopyDisp, flush_list). */
        clut_ring_epoch = psp_gx_state_epoch;
        clut_ring_used = 0;
    }
}

static const void *frame_copy(u32 slot, const void *entries, u32 bytes) {
    static int reported;
    u8 *dst;
    ring_check_list();
    if (clut_copy_epoch[slot] == clut_ring_epoch && clut_copy_version[slot] == tlut_version[slot] &&
        clut_copy[slot] != NULL) {
        return clut_copy[slot];
    }
    if (clut_ring_used + bytes > CLUT_RING_BYTES) {
        if (!reported) {
            OSReport("GX: palette copies full this frame; palettes may change under queued draws\n");
            reported = 1;
        }
        return entries;
    }
    dst = clut_ring + clut_ring_used;
    clut_ring_used += (bytes + 63) & ~63u;
    memcpy(dst, entries, bytes);
    sceKernelDcacheWritebackRange(dst, (bytes + 63) & ~63u);
    clut_copy[slot] = dst;
    clut_copy_version[slot] = tlut_version[slot];
    clut_copy_epoch[slot] = clut_ring_epoch;
    return dst;
}

/* sceGuClutLoad counts blocks of 32 bytes. */
static int clut_blocks(u32 bytes) {
    return (int)((bytes + 31) / 32);
}

static void load_palette(const PspTexObj *t, int psm) {
    if (!palettes_ready) {
        init_palettes();
    }
    if (t->indexed) {
        u32 slot = t->tlut_name % MAX_TLUTS;
        const PspTlutObj *p = &tluts[slot];
        int clut_psm = p->format == GX_TL_RGB565 ? GU_PSM_5650 : GU_PSM_4444;
        u32 count = p->count ? p->count : (psm == PSPL_T4 ? 16 : 256);
        if (p->entries == NULL) {
            return;
        }
        if (count > 512) {
            count = 512; /* the GE's palette memory: 1 KB */
        }
        static u32 *wide_copy[MAX_TLUTS];
        static u32 wide_version[MAX_TLUTS], wide_epoch[MAX_TLUTS];
        ring_check_list();
        if (psp_gx_debug_mode == 2 && count <= 256 && wide_copy[slot] != NULL && wide_epoch[slot] == clut_ring_epoch &&
            wide_version[slot] == tlut_version[slot]) {
            sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
            sceGuClutLoad(clut_blocks(count * 4), wide_copy[slot]);
            return;
        }
        if (psp_gx_debug_mode == 2 && count <= 256 && clut_ring_used + 1024 <= CLUT_RING_BYTES) {
            /* Diagnostic: the palette as 8888. */
            u32 *dst = (u32 *)(clut_ring + clut_ring_used);
            const u16 *src = (const u16 *)p->entries;
            u32 i;
            clut_ring_used += 1024;
            wide_copy[slot] = dst;
            wide_version[slot] = tlut_version[slot];
            wide_epoch[slot] = clut_ring_epoch;
            for (i = 0; i < count; i++) {
                u32 c = src[i], r, g, b, a;
                if (clut_psm == GU_PSM_5650) {
                    r = (c & 31) * 255 / 31, g = ((c >> 5) & 63) * 255 / 63, b = (c >> 11) * 255 / 31, a = 255;
                } else {
                    r = (c & 15) * 17, g = ((c >> 4) & 15) * 17, b = ((c >> 8) & 15) * 17, a = (c >> 12) * 17;
                }
                dst[i] = r | g << 8 | b << 16 | a << 24;
            }
            sceKernelDcacheWritebackRange(dst, 1024);
            sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
            sceGuClutLoad(clut_blocks(count * 4), dst);
            return;
        }
        sceGuClutMode(clut_psm, 0, 0xFF, 0);
        {
            const void *clut = frame_copy(slot, p->entries, count * 2);
            if (psp_gx_dump_pending) {
                const u16 *e = (const u16 *)clut;
                OSReport("GE dump: palette slot %u (%u entries, format %u) from %p, copy %p: %04x %04x %04x %04x %04x "
                         "%04x %04x %04x\n",
                         (unsigned)slot, (unsigned)count, (unsigned)p->format, p->entries, clut, e[0], e[1], e[2], e[3],
                         e[4], e[5], e[6], e[7]);
            }
            if (psp_gx_debug_mode == 4) {
                /* diagnostic: palette loads after an emptied texture cache */
                sceGuTexFlush();
                sceGuTexSync();
            }
            sceGuClutLoad(clut_blocks(count * 2), clut);
        }
    } else if (t->format == GXL_I4) {
        sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
        sceGuClutLoad(clut_blocks(sizeof(grey16)), grey16);
    } else if (t->format == GXL_IA4) {
        sceGuClutMode(GU_PSM_4444, 0, 0xFF, 0);
        sceGuClutLoad(clut_blocks(sizeof(ia4_palette)), ia4_palette);
    } else {
        sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
        sceGuClutLoad(clut_blocks(sizeof(grey256)), grey256);
    }
}

static void bind(const PspTexObj *t) {
    GxlLayout layout;
    int i;
    if (t->image == NULL) {
        return;
    }
    gxl_layout(t->format, t->width, t->height, t->levels, &layout);
    if (t->indexed) {
        watch_image(t);
    }
    if ((layout.psm == PSPL_T4 || layout.psm == PSPL_T8 || layout.psm == PSPL_T16) && psp_gx_debug_mode != 6) {
        if (psp_gx_debug_mode == 5) {
            psp_gx_drain(); /* diagnostic: the GE idle before the palette load */
        }
        load_palette(t, layout.psm);
    }
    sceGuTexMode(layout.psm == PSPL_DXT1 ? GU_PSM_DXT1 : layout.psm, layout.levels - 1, 0, layout.swizzled);
    for (i = 0; i < layout.levels; i++) {
        const GxlLevel *l = &layout.level[i];
        sceGuTexImage(i, (int)l->width, (int)l->height, (int)l->bufw, (u8 *)t->image + l->offset);
    }
    sceGuTexFilter(psp_filter(t->min_filter), psp_filter(t->mag_filter));
    sceGuTexWrap(psp_wrap(t->wrap_s), psp_wrap(t->wrap_t));
    if (layout.levels > 1) {
        sceGuTexLevelMode(GU_TEXTURE_AUTO, t->lod_bias);
    }
    if ((layout.psm == PSPL_T4 || layout.psm == PSPL_T8 || layout.psm == PSPL_T16) && psp_gx_debug_mode == 6) {
        load_palette(t, layout.psm); /* diagnostic: the palette load last, just before the draw */
    }
}

static PspTexObj bound;

void GXLoadTexObj(GXTexObj *obj, GXTexMapID id) {
    if ((u32)id < MAX_MAPS) {
        maps[id] = *tex(obj);
    }
}

int psp_gx_bind_texture(int map) {
    const PspTexObj *t;
    if (map < 0 || map >= MAX_MAPS || maps[map].image == NULL) {
        return 0;
    }
    t = &maps[map];
    if (psp_gx_dump_armed && t->indexed && t->tlut_name == PSP_GX_DUMP_TLUT) {
        psp_gx_dump_armed = 0;
        psp_gx_dump_pending = 1;
        OSReport("GE dump: texture %p %ux%u format %u TLUT %u (bound already: %d); clut_ring %p, tlut_memory %p, "
                 "clut_copy %p\n",
                 t->image, (unsigned)t->width, (unsigned)t->height, (unsigned)t->format, (unsigned)t->tlut_name,
                 bound_valid && memcmp(&bound, t, sizeof(bound)) == 0, clut_ring, tlut_memory, clut_copy);
        OSReport("GE dump: texels %08x %08x %08x %08x\n", ((const u32 *)t->image)[0], ((const u32 *)t->image)[1],
                 ((const u32 *)t->image)[2], ((const u32 *)t->image)[3]);
    }
    /* GXLoadTlut and GXInvalidateTexAll clear bound_valid, so a palette that
     * changes is loaded again; an unchanged one is not (indexed textures,
     * the menu font among them, used to reload theirs on every draw). */
    if (psp_gx_debug_mode == 3) {
        bound_valid = 0; /* diagnostics: bind (and load the palette) every draw */
    }
    if (!bound_valid || memcmp(&bound, t, sizeof(bound)) != 0) {
        bind(t);
        bound = *t;
        bound_valid = 1;
    }
    return 1;
}

int psp_gx_bound_t8(const u8 **image, int *width, int *height, const u16 **clut, int *entries) {
    const PspTlutObj *p;
    if (!bound_valid || !bound.indexed || bound.format != GX_TF_C8) {
        return 0;
    }
    p = &tluts[bound.tlut_name % MAX_TLUTS];
    if (p->entries == NULL || p->format == GX_TL_RGB565) {
        return 0;
    }
    *image = (const u8 *)bound.image;
    *width = bound.width;
    *height = bound.height;
    *clut = (const u16 *)p->entries;
    *entries = p->count ? p->count : 256;
    return 1;
}

void psp_gx_texture_signature(int map, u32 sig[8]) {
    memset(sig, 0, 8 * sizeof(u32));
    if (map < 0 || map >= MAX_MAPS || maps[map].image == NULL) {
        return;
    }
    memcpy(sig, &maps[map], sizeof(PspTexObj) <= 7 * sizeof(u32) ? sizeof(PspTexObj) : 7 * sizeof(u32));
    if (maps[map].indexed) {
        sig[7] = tlut_version[maps[map].tlut_name % MAX_TLUTS] | 0x80000000u;
    }
}
