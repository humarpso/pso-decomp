/* Big triangles of the area scenes, cut near the camera.
 *
 * The GE drops a whole triangle when one of its corners lands more than
 * about 2048 pixels from the screen's centre (after trimming it at the near
 * plane): a big triangle near the camera, a stretch of floor under it or a
 * long wall beside it, vanishes and leaves a hole. Cut offline into pieces
 * of at most 56 units, the scenes no longer fit in memory, so the converter
 * only marks the blocks with longer edges (GE_LIST_CUTTABLE, with their
 * bounding sphere: psp_resources/formats/ginja.py), and this cuts the ones
 * near the camera when they are drawn, into a fixed pool: each entry is a
 * GE list of its own over the block's vertices plus the midpoints, as
 * triangles with 16-bit indices. A block far from the camera draws as it
 * is; its triangles are small on the screen.
 *
 * The pool's entries are reused least recently drawn first, never one drawn
 * in the frame the GE has not finished (gx.c waits for it at each frame's
 * end). When the pool cannot take a block, or this frame already cut its
 * share, the block draws uncut this time. */

#include <pspkernel.h>
#include <math.h>
#include <string.h>

#include "gx_internal.h"

void *psp_alloc_block(const char *name, u32 size, u32 align); /* os.c */

#define CUT_POOL_BYTES (256u << 10)
#define CUT_ENTRIES 192
#define CUT_MAX_EDGE 56.0f /* as formats/ginja.py's MAX_EDGE */
#define CUT_MAX_DEPTH 4    /* halvings of one triangle at most: sixteen pieces */
#define CUT_BUILDS_PER_FRAME 4
/* Near the camera: the block's sphere reaches in front of the camera closer
 * than this many radii plus this many units (and not wholly behind it). */
#define CUT_NEAR_RADII 1.25f
#define CUT_NEAR_UNITS 64.0f

typedef struct {
    const PspGeList *block;
    u8 *mem;
    u32 size;
    u32 used_frame;
} CutEntry;

static u8 *pool;
static CutEntry entries[CUT_ENTRIES]; /* the live ones first, sorted by address */
static int entry_count;
static u32 build_frame, builds_this_frame;
static u32 stat_near, stat_built, stat_skipped;

void psp_gx_cut_reserve_memory(void) {
    if (pool == NULL) {
        pool = (u8 *)psp_alloc_block("GX cut triangles", CUT_POOL_BYTES, 64);
    }
}

void psp_gx_cut_take_stats(u32 *near, u32 *built, u32 *skipped) {
    *near = stat_near;
    *built = stat_built;
    *skipped = stat_skipped;
    stat_near = stat_built = stat_skipped = 0;
}

/* ---------------------------------------------------------------------------
 * The block's vertices
 * ------------------------------------------------------------------------- */

typedef struct {
    int tex, color, normal, pos; /* GE formats: 0 none, else the VTYPE field */
    int tex_at, color_at, normal_at, pos_at;
    int stride;
    f32 step; /* 16-bit positions: units per step */
} Layout;

static int component(int *offset, int *largest, int size, int align) {
    int at;
    *offset += -*offset & (align - 1);
    at = *offset;
    *offset += size;
    if (align > *largest) {
        *largest = align;
    }
    return at;
}

/* Only the formats the converter writes. */
static int read_layout(u32 vtype, f32 step, Layout *l) {
    static const int sizes[4] = {0, 1, 2, 4};
    int offset = 0, largest = 1;
    memset(l, 0, sizeof(*l));
    l->tex = vtype & 3;
    l->color = (vtype >> 2) & 7;
    l->normal = (vtype >> 5) & 3;
    l->pos = (vtype >> 7) & 3;
    if (l->tex == 1 || (l->color != 0 && l->color != 7) || l->normal > 1 || l->pos < 2 || (vtype & ~0x19FFu) != 0) {
        return 0; /* no weights, morphs or other formats */
    }
    if (l->tex) {
        l->tex_at = component(&offset, &largest, 2 * sizes[l->tex], sizes[l->tex]);
    }
    if (l->color) {
        l->color_at = component(&offset, &largest, 4, 4);
    }
    if (l->normal) {
        l->normal_at = component(&offset, &largest, 3, 1);
    }
    l->pos_at = component(&offset, &largest, 3 * sizes[l->pos], sizes[l->pos]);
    l->stride = offset + (-offset & (largest - 1));
    l->step = step;
    return 1;
}

static void position(const Layout *l, const u8 *v, f32 out[3]) {
    if (l->pos == 3) {
        memcpy(out, v + l->pos_at, 12);
    } else {
        s16 q[3];
        memcpy(q, v + l->pos_at, 6);
        out[0] = q[0] * l->step, out[1] = q[1] * l->step, out[2] = q[2] * l->step;
    }
}

static f32 distance2(const f32 a[3], const f32 b[3]) {
    f32 x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x * x + y * y + z * z;
}

/* The vertex halfway between a and b, the same whichever comes first (two
 * triangles cutting their shared edge make the same point). */
static void midpoint(const Layout *l, const u8 *a, const u8 *b, u8 *m) {
    int i;
    memset(m, 0, (size_t)l->stride);
    if (l->tex == 2) {
        for (i = 0; i < 2; i++) {
            u16 x, y, r;
            memcpy(&x, a + l->tex_at + 2 * i, 2);
            memcpy(&y, b + l->tex_at + 2 * i, 2);
            r = (u16)(((u32)x + y + 1) >> 1);
            memcpy(m + l->tex_at + 2 * i, &r, 2);
        }
    } else if (l->tex == 3) {
        for (i = 0; i < 2; i++) {
            f32 x, y, r;
            memcpy(&x, a + l->tex_at + 4 * i, 4);
            memcpy(&y, b + l->tex_at + 4 * i, 4);
            r = (x + y) * 0.5f;
            memcpy(m + l->tex_at + 4 * i, &r, 4);
        }
    }
    if (l->color) {
        for (i = 0; i < 4; i++) {
            m[l->color_at + i] = (u8)(((u32)a[l->color_at + i] + b[l->color_at + i] + 1) >> 1);
        }
    }
    if (l->normal) {
        for (i = 0; i < 3; i++) {
            m[l->normal_at + i] = (u8)(s8)(((s32)(s8)a[l->normal_at + i] + (s8)b[l->normal_at + i]) / 2);
        }
    }
    if (l->pos == 3) {
        for (i = 0; i < 3; i++) {
            f32 x, y, r;
            memcpy(&x, a + l->pos_at + 4 * i, 4);
            memcpy(&y, b + l->pos_at + 4 * i, 4);
            r = (x + y) * 0.5f;
            memcpy(m + l->pos_at + 4 * i, &r, 4);
        }
    } else {
        for (i = 0; i < 3; i++) {
            s16 x, y, r;
            memcpy(&x, a + l->pos_at + 2 * i, 2);
            memcpy(&y, b + l->pos_at + 2 * i, 2);
            r = (s16)(((s32)x + y) >> 1);
            memcpy(m + l->pos_at + 2 * i, &r, 2);
        }
    }
}

/* ---------------------------------------------------------------------------
 * Cutting
 * ------------------------------------------------------------------------- */

typedef struct {
    const Layout *l;
    u8 *verts;    /* the block's vertices, then the midpoints (NULL: count only) */
    u16 *indices; /* NULL: count only */
    u32 vert_count, index_count;
} Cut;

static const u8 *vertex(const Cut *c, const u8 *base, u32 i) {
    return (c->verts != NULL ? c->verts : base) + i * (u32)c->l->stride;
}

/* The triangle a b c, halved across its longest edge until no edge is
 * longer than CUT_MAX_EDGE (winding kept). When only counting, the
 * midpoints are not made, so the decisions read the block's vertices and
 * the midpoints in a scratch area. */
static void cut_triangle(Cut *c, const u8 *base, const u8 *pa, const u8 *pb, const u8 *pc, u32 a, u32 b, u32 cc,
                         int depth) {
    f32 xa[3], xb[3], xc[3], ab, bc, ca, longest;
    u8 scratch[32];
    const u8 *pm;
    u32 m;
    (void)base;
    position(c->l, pa, xa);
    position(c->l, pb, xb);
    position(c->l, pc, xc);
    ab = distance2(xa, xb), bc = distance2(xb, xc), ca = distance2(xc, xa);
    longest = ab > bc ? (ab > ca ? ab : ca) : (bc > ca ? bc : ca);
    if (depth >= CUT_MAX_DEPTH || longest <= CUT_MAX_EDGE * CUT_MAX_EDGE) {
        if (c->indices != NULL) {
            c->indices[c->index_count] = (u16)a;
            c->indices[c->index_count + 1] = (u16)b;
            c->indices[c->index_count + 2] = (u16)cc;
        }
        c->index_count += 3;
        return;
    }
    /* Rotate so that the longest edge is a-b. */
    if (longest == bc) {
        const u8 *pt = pa;
        u32 t = a;
        pa = pb, pb = pc, pc = pt;
        a = b, b = cc, cc = t;
    } else if (longest == ca) {
        const u8 *pt = pc;
        u32 t = cc;
        pc = pb, pb = pa, pa = pt;
        cc = b, b = a, a = t;
    }
    m = c->vert_count++;
    if (c->verts != NULL) {
        midpoint(c->l, pa, pb, c->verts + m * (u32)c->l->stride);
        pm = c->verts + m * (u32)c->l->stride;
    } else {
        midpoint(c->l, pa, pb, scratch);
        pm = scratch;
    }
    {
        /* pm may be the scratch: the first half's own cuts reuse it, so
         * the second half gets a copy. */
        u8 keep[32];
        memcpy(keep, pm, (size_t)c->l->stride);
        cut_triangle(c, base, pa, pm, pc, a, m, cc, depth + 1);
        cut_triangle(c, base, keep, pb, pc, m, b, cc, depth + 1);
    }
}

typedef struct {
    u32 vtype;
    const u8 *verts;
    const u8 *indices;
    int prims;
    u32 prim_type[8], prim_count[8];
    u32 vert_count; /* the highest index plus one */
} Source;

static u32 index_at(const Source *s, u32 i) {
    if (s->vtype & (2u << 11)) {
        u16 v;
        memcpy(&v, s->indices + 2 * i, 2);
        return v;
    }
    return s->indices[i];
}

/* The block's list: ORIGIN, BASE 0, VTYPE, VADDR, IADDR, PRIMs, OFFSET 0,
 * RET, with addresses from the ORIGIN command. */
static int read_source(const PspGeList *h, Source *s) {
    const u32 *cmd = (const u32 *)((const u8 *)h + h->list_offset);
    const u8 *origin = (const u8 *)cmd;
    int n;
    u32 total = 0, i;
    memset(s, 0, sizeof(*s));
    for (n = 0; n < 64; n++) {
        u32 op = cmd[n] >> 24, arg = cmd[n] & 0xFFFFFF;
        if (op == 0x0B) { /* RET */
            break;
        } else if (op == 0x12) {
            s->vtype = arg;
        } else if (op == 0x01) {
            s->verts = origin + arg;
        } else if (op == 0x02) {
            s->indices = origin + arg;
        } else if (op == 0x04) {
            if (s->prims == 8) {
                return 0;
            }
            s->prim_type[s->prims] = (arg >> 16) & 7;
            s->prim_count[s->prims] = arg & 0xFFFF;
            total += arg & 0xFFFF;
            s->prims++;
        }
    }
    if (s->verts == NULL || s->indices == NULL || s->prims == 0 || !(s->vtype & (3u << 11))) {
        return 0;
    }
    for (i = 0; i < total; i++) {
        u32 v = index_at(s, i);
        if (v + 1 > s->vert_count) {
            s->vert_count = v + 1;
        }
    }
    return 1;
}

/* Every triangle of the block through cut_triangle. */
static int cut_block(const Source *s, Cut *c) {
    u32 first = 0;
    int p;
    for (p = 0; p < s->prims; p++) {
        u32 type = s->prim_type[p], count = s->prim_count[p], k;
        for (k = 0; k + 2 < count; k += type == GU_TRIANGLES ? 3 : 1) {
            u32 a, b, cc;
            if (type == GU_TRIANGLES) {
                a = index_at(s, first + k), b = index_at(s, first + k + 1), cc = index_at(s, first + k + 2);
            } else if (type == GU_TRIANGLE_STRIP) {
                a = index_at(s, first + k + (k & 1)), b = index_at(s, first + k + 1 - (k & 1));
                cc = index_at(s, first + k + 2);
            } else if (type == GU_TRIANGLE_FAN) {
                a = index_at(s, first), b = index_at(s, first + k + 1), cc = index_at(s, first + k + 2);
            } else {
                return 0;
            }
            cut_triangle(c, s->verts, vertex(c, s->verts, a), vertex(c, s->verts, b), vertex(c, s->verts, cc), a, b,
                         cc, 0);
            if (c->vert_count > 0xFFFF) {
                return 0;
            }
        }
        first += count;
    }
    return 1;
}

/* ---------------------------------------------------------------------------
 * The pool
 * ------------------------------------------------------------------------- */

static void remove_entry(int i) {
    entries[i].block = NULL;
    memmove(&entries[i], &entries[i + 1], (size_t)(entry_count - i - 1) * sizeof(entries[0]));
    entry_count--;
}

/* Room for size bytes (64-aligned): the first gap that takes it, after
 * dropping least recently drawn entries as needed. Returns the entry slot
 * to fill (its mem set), or -1. */
static int allocate(u32 size) {
    size = (size + 63) & ~63u;
    if (size > CUT_POOL_BYTES) {
        return -1;
    }
    for (;;) {
        u8 *at = pool;
        int i, oldest = -1;
        if (entry_count < CUT_ENTRIES) {
            for (i = 0; i <= entry_count; i++) {
                u8 *end = i < entry_count ? entries[i].mem : pool + CUT_POOL_BYTES;
                if ((u32)(end - at) >= size) {
                    memmove(&entries[i + 1], &entries[i], (size_t)(entry_count - i) * sizeof(entries[0]));
                    entry_count++;
                    entries[i].mem = at;
                    entries[i].size = size;
                    return i;
                }
                if (i < entry_count) {
                    at = entries[i].mem + entries[i].size;
                }
            }
        }
        for (i = 0; i < entry_count; i++) {
            if (entries[i].used_frame != psp_gx_frame_count &&
                (oldest < 0 || entries[i].used_frame < entries[oldest].used_frame)) {
                oldest = i;
            }
        }
        if (oldest < 0) {
            return -1; /* everything is in this frame's drawing */
        }
        remove_entry(oldest);
    }
}

static int find_entry(const PspGeList *h) {
    int i;
    for (i = 0; i < entry_count; i++) {
        if (entries[i].block == h) {
            return i;
        }
    }
    return -1;
}

static void put(u32 **p, u32 op, u32 arg) {
    *(*p)++ = op << 24 | (arg & 0xFFFFFF);
}

/* A cut copy of the block in the pool, or -1. */
static int build(const PspGeList *h) {
    const PspGeListPos16 *g = (const PspGeListPos16 *)((const u8 *)h + GE_LIST_POS16_AT);
    Source s;
    Layout l;
    Cut count, cut;
    u32 list_bytes, vert_bytes, index_bytes, prims, k;
    int e;
    u32 *cmd;
    u8 *verts;
    u16 *indices;
    if (!read_source(h, &s) || !read_layout(s.vtype, (h->flags & GE_LIST_POS16) ? g->step : 1.0f, &l) ||
        l.stride > 32) {
        return -1;
    }
    memset(&count, 0, sizeof(count));
    count.l = &l;
    count.vert_count = s.vert_count;
    if (!cut_block(&s, &count)) {
        return -1;
    }
    prims = (count.index_count + 0xFFFE) / 0xFFFF;
    list_bytes = (7 + prims) * 4;
    list_bytes = (list_bytes + 15) & ~15u;
    vert_bytes = count.vert_count * (u32)l.stride;
    vert_bytes = (vert_bytes + 3) & ~3u;
    index_bytes = count.index_count * 2;
    e = allocate(list_bytes + vert_bytes + index_bytes);
    if (e < 0) {
        return -1;
    }
    entries[e].block = h;
    cmd = (u32 *)entries[e].mem;
    verts = entries[e].mem + list_bytes;
    indices = (u16 *)(verts + vert_bytes);
    memcpy(verts, s.verts, s.vert_count * (u32)l.stride);
    memset(&cut, 0, sizeof(cut));
    cut.l = &l;
    cut.verts = verts;
    cut.indices = indices;
    cut.vert_count = s.vert_count;
    cut_block(&s, &cut);
    put(&cmd, 0x10, (u32)(uaddr)verts >> 8 & 0xF0000); /* BASE */
    put(&cmd, 0x01, (u32)(uaddr)verts);                 /* VADDR */
    put(&cmd, 0x10, (u32)(uaddr)indices >> 8 & 0xF0000);
    put(&cmd, 0x02, (u32)(uaddr)indices); /* IADDR */
    put(&cmd, 0x12, (s.vtype & ~(3u << 11)) | 2u << 11); /* VTYPE, 16-bit indices */
    for (k = 0; k < cut.index_count; k += 0xFFFF) {
        u32 n = cut.index_count - k < 0xFFFF ? cut.index_count - k : 0xFFFF;
        n -= n % 3;
        put(&cmd, 0x04, (u32)GU_TRIANGLES << 16 | n); /* PRIM */
    }
    put(&cmd, 0x10, 0); /* BASE 0, as the blocks leave it */
    put(&cmd, 0x0B, 0); /* RET */
    sceKernelDcacheWritebackRange(entries[e].mem, entries[e].size);
    return e;
}

/* ---------------------------------------------------------------------------
 * The draw
 * ------------------------------------------------------------------------- */

const void *psp_gx_cut_list(const PspGeList *h, f32 (*mv)[4]) {
    const f32 *sphere = (const f32 *)((const u8 *)h + GE_LIST_BOUNDS_AT);
    f32 depth, scale, r, c;
    int e;
    if (pool == NULL || !(h->flags & GE_LIST_CUTTABLE)) {
        return NULL;
    }
    /* The sphere in view space (GX's camera looks down -z). */
    depth = -(mv[2][0] * sphere[0] + mv[2][1] * sphere[1] + mv[2][2] * sphere[2] + mv[2][3]);
    scale = mv[0][0] * mv[0][0] + mv[1][0] * mv[1][0] + mv[2][0] * mv[2][0];
    c = mv[0][1] * mv[0][1] + mv[1][1] * mv[1][1] + mv[2][1] * mv[2][1];
    scale = c > scale ? c : scale;
    c = mv[0][2] * mv[0][2] + mv[1][2] * mv[1][2] + mv[2][2] * mv[2][2];
    scale = c > scale ? c : scale;
    r = sphere[3] * sqrtf(scale);
    if (depth < -r || depth > r * CUT_NEAR_RADII + CUT_NEAR_UNITS) {
        return NULL;
    }
    stat_near++;
    e = find_entry(h);
    if (e < 0) {
        if (build_frame != psp_gx_frame_count) {
            build_frame = psp_gx_frame_count;
            builds_this_frame = 0;
        }
        if (builds_this_frame >= CUT_BUILDS_PER_FRAME || (e = build(h)) < 0) {
            stat_skipped++;
            return NULL;
        }
        builds_this_frame++;
        stat_built++;
    }
    entries[e].used_frame = psp_gx_frame_count;
    return entries[e].mem;
}
