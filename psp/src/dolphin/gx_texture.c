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

static const void *frame_copy(u32 slot, const void *entries, u32 bytes) {
    static int reported;
    u8 *dst;
    if (clut_ring_epoch != psp_gx_state_epoch) {
        /* A new list: the GE has finished the old one (GXCopyDisp, flush_list). */
        clut_ring_epoch = psp_gx_state_epoch;
        clut_ring_used = 0;
    }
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
        sceGuClutMode(clut_psm, 0, 0xFF, 0);
        sceGuClutLoad(clut_blocks(count * 2), frame_copy(slot, p->entries, count * 2));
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

/* A texture's GE setup (mode, each level's address, width and size,
 * filter, wrap, level mode), worked out once per texture object and sent
 * as raw commands with one texture cache flush at the end. pspGu's
 * sceGuTexMode and sceGuTexImage each flush the cache: a mipmapped texture
 * flushed it up to nine times a bind, and the GE then read its texels from
 * RAM again, slowing the CPU's own memory accesses too. */
#define BIND_CACHE 128
#define BIND_COMMANDS (4 + 3 * GXL_MAX_LEVELS + 2)
typedef struct {
    PspTexObj key;
    u8 valid, count, paletted, psm;
    u32 bytes; /* all its levels */
    u32 command[BIND_COMMANDS]; /* cmd << 24 | argument */
} BindEntry;
static BindEntry bind_cache[BIND_CACHE];
static u32 frame_binds;
#define FRAME_SEEN 512
static const void *frame_seen[FRAME_SEEN];
static u32 frame_textures, frame_texture_bytes;

/* pspGu's getExp: the size's log2, at most 9. */
static u32 size_exp(u32 v) {
    u32 i;
    for (i = 9; i > 0 && !((v >> i) & 1); i--) {
    }
    return i;
}

static const BindEntry *bind_commands(const PspTexObj *t) {
    u32 h = (((uaddr)t->image >> 4) ^ ((uaddr)t->image >> 13) ^ t->format ^ ((u32)t->tlut_name << 3)) % BIND_CACHE;
    BindEntry *e = &bind_cache[h];
    GxlLayout layout;
    u32 *c;
    int i;
    if (e->valid && memcmp(&e->key, t, sizeof(*t)) == 0) {
        return e;
    }
    gxl_layout(t->format, t->width, t->height, t->levels, &layout);
    c = e->command;
    *c++ = 0xC2u << 24 | (u32)(layout.levels - 1) << 16 | (u32)layout.swizzled;
    *c++ = 0xC3u << 24 | (u32)(layout.psm == PSPL_DXT1 ? GU_PSM_DXT1 : layout.psm);
    for (i = 0; i < layout.levels; i++) {
        const GxlLevel *l = &layout.level[i];
        uaddr a = (uaddr)t->image + l->offset;
        *c++ = (0xA0u + i) << 24 | (a & 0xFFFFFF);
        *c++ = (0xA8u + i) << 24 | ((a >> 8) & 0x0F0000) | l->bufw;
        *c++ = (0xB8u + i) << 24 | size_exp(l->height) << 8 | size_exp(l->width);
    }
    *c++ = 0xC6u << 24 | (u32)psp_filter(t->mag_filter) << 8 | (u32)psp_filter(t->min_filter);
    *c++ = 0xC7u << 24 | (u32)psp_wrap(t->wrap_t) << 8 | (u32)psp_wrap(t->wrap_s);
    if (layout.levels > 1) {
        int bias = (int)(t->lod_bias * 16.0f);
        bias = bias < -128 ? -128 : bias > 127 ? 127 : bias;
        *c++ = 0xC8u << 24 | ((u32)bias & 0xFF) << 16 | GU_TEXTURE_AUTO;
    }
    *c++ = 0xCBu << 24; /* texture cache flush */
    e->count = (u8)(c - e->command);
    e->paletted = layout.psm == PSPL_T4 || layout.psm == PSPL_T8 || layout.psm == PSPL_T16;
    e->psm = (u8)layout.psm;
    e->bytes = layout.total;
    e->key = *t;
    e->valid = 1;
    return e;
}

static void bind(const PspTexObj *t) {
    const BindEntry *e;
    int i;
    if (t->image == NULL) {
        return;
    }
    e = bind_commands(t);
    for (i = 0; i < e->count; i++) {
        sceGuSendCommandi((int)(e->command[i] >> 24), (int)(e->command[i] & 0xFFFFFF));
    }
    frame_binds++;
    {
        /* The frame's distinct textures and their size (the frame report). */
        u32 h = ((uaddr)t->image >> 4) % FRAME_SEEN;
        u32 n;
        for (n = 0; n < FRAME_SEEN && frame_seen[h] != NULL && frame_seen[h] != t->image; n++) {
            h = (h + 1) % FRAME_SEEN;
        }
        if (n < FRAME_SEEN && frame_seen[h] == NULL) {
            frame_seen[h] = t->image;
            frame_textures++;
            frame_texture_bytes += e->bytes;
        }
    }
    /* The palette last, after the texture's setup (its cache flush among
     * it): loaded before it, the palette a real PSP ends up with is garbled
     * whenever the GE is still busy with earlier draws, the HUD's status
     * window drawing cyan where its background is dark and the damage
     * numbers with a white box. PPSSPP draws it either way. */
    if (e->paletted) {
        load_palette(t, e->psm);
    }
}

u32 psp_gx_take_bind_count(u32 *textures, u32 *bytes) {
    u32 n = frame_binds;
    *textures = frame_textures;
    *bytes = frame_texture_bytes;
    frame_binds = frame_textures = frame_texture_bytes = 0;
    memset(frame_seen, 0, sizeof(frame_seen));
    return n;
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
    /* GXLoadTlut and GXInvalidateTexAll clear bound_valid, so a palette that
     * changes is loaded again; an unchanged one is not (indexed textures,
     * the menu font among them, used to reload theirs on every draw). */
    if (!bound_valid || memcmp(&bound, t, sizeof(bound)) != 0) {
        bind(t);
        bound = *t;
        bound_valid = 1;
    }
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
