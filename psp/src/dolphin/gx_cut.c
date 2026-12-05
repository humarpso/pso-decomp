/* Big triangles of the area scenes, cut where the GE would drop them.
 *
 * The GE drops a whole triangle when one of its corners lands outside its
 * 4096-pixel screen space (after trimming the triangle at the near plane):
 * a big triangle near the camera, a stretch of floor under it or a long wall
 * beside it, vanishes and leaves a hole. Cut offline into pieces of at most
 * 56 units, the scenes no longer fit in memory, so the converter only marks
 * the blocks with longer edges (GE_LIST_CUTTABLE, with their bounding
 * sphere: psp_resources/formats/ginja.py), and this finds, each frame, the
 * triangles of those blocks the GE would drop.
 *
 * A marked block near the camera has its vertices projected as the GE
 * would. If none of its big triangles would be dropped, it draws as it is.
 * Otherwise it draws in two parts from a per-frame buffer: the block's
 * vertices with an index list that leaves those triangles out, and the
 * triangles themselves cut into halves, again and again, only as far as a
 * piece would still be dropped (or twelve halvings deep), leaving out the
 * pieces wholly out of sight (the GE drops a triangle crossing the near
 * plane far to the side however small it is, but nothing of it would
 * show). A dropped triangle
 * is never also drawn whole, so the GE's own choice on a triangle at the
 * edge does not matter. When the frame's buffer is full, the block draws as
 * it is. */

#include <pspkernel.h>
#include <math.h>
#include <string.h>

#include "gx_internal.h"

void *psp_alloc_block(const char *name, u32 size, u32 align); /* os.c */

#define CUT_RING_BYTES (160u << 10)
#define CUT_BIG_EDGE 56.0f   /* as formats/ginja.py's MAX_EDGE: shorter edges are left alone */
#define CUT_MAX_DEPTH 12     /* halvings of one triangle at most (only where still dropped) */
#define CUT_MIN_EDGE 4.0f    /* pieces this small are not halved again */
#define CUT_MAX_VERTICES 2048 /* the projected vertices of one block */
#define CUT_MAX_STRIDE 48      /* bytes a vertex: the blocks', and the immediate path's GeVertex (36) */
/* Near the camera: the block's sphere reaches in front of the camera closer
 * than this many radii plus this many units (and not wholly behind it). */
#define CUT_NEAR_RADII 1.25f
#define CUT_NEAR_UNITS 64.0f

static u8 *ring;
static u32 ring_used, ring_frame;
static u32 stat_near, stat_cut_blocks, stat_dropped, stat_pieces, stat_full;

void psp_gx_cut_reserve_memory(void) {
    if (ring == NULL) {
        ring = (u8 *)psp_alloc_block("GX cut triangles", CUT_RING_BYTES, 64);
    }
}

void psp_gx_cut_take_stats(u32 *near, u32 *cut_blocks, u32 *dropped, u32 *pieces, u32 *full) {
    *near = stat_near;
    *cut_blocks = stat_cut_blocks;
    *dropped = stat_dropped;
    *pieces = stat_pieces;
    *full = stat_full;
    stat_near = stat_cut_blocks = stat_dropped = stat_pieces = stat_full = 0;
}

/* Room in this frame's buffer (the GE has finished the previous frame's
 * drawing when the frame count moves on: gx.c waits for it). */
static u8 *ring_take(u32 n) {
    u8 *p;
    if (ring_frame != psp_gx_frame_count) {
        ring_frame = psp_gx_frame_count;
        ring_used = 0;
    }
    n = (n + 15) & ~15u;
    if (ring == NULL || ring_used + n > CUT_RING_BYTES) {
        return NULL;
    }
    p = ring + ring_used;
    ring_used += n;
    return p;
}

/* ---------------------------------------------------------------------------
 * The block's vertices
 * ------------------------------------------------------------------------- */

typedef struct {
    int tex, color, normal, pos; /* GE formats: 0 none, else the VTYPE field */
    int tex_at, color_at, normal_at, pos_at;
    int stride;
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
static int read_layout(u32 vtype, Layout *l) {
    static const int sizes[4] = {0, 1, 2, 4};
    int offset = 0, largest = 1;
    memset(l, 0, sizeof(*l));
    l->tex = vtype & 3;
    l->color = (vtype >> 2) & 7;
    l->normal = (vtype >> 5) & 3;
    l->pos = (vtype >> 7) & 3;
    if (l->tex == 1 || (l->color != 0 && l->color != 4 && l->color != 7) || l->normal == 2 || l->pos < 2 ||
        (vtype & ~0x19FFu) != 0) {
        return 0; /* no weights, morphs or other formats */
    }
    if (l->tex) {
        l->tex_at = component(&offset, &largest, 2 * sizes[l->tex], sizes[l->tex]);
    }
    if (l->color == 7) {
        l->color_at = component(&offset, &largest, 4, 4);
    } else if (l->color == 4) { /* RGB565 */
        l->color_at = component(&offset, &largest, 2, 2);
    }
    if (l->normal) {
        l->normal_at = component(&offset, &largest, 3 * sizes[l->normal], sizes[l->normal]);
    }
    l->pos_at = component(&offset, &largest, 3 * sizes[l->pos], sizes[l->pos]);
    l->stride = offset + (-offset & (largest - 1));
    return l->stride <= CUT_MAX_STRIDE;
}

/* The position as the GE reads it (16-bit: value / 32768). */
static void ge_position(const Layout *l, const u8 *v, f32 out[3]) {
    if (l->pos == 3) {
        memcpy(out, v + l->pos_at, 12);
    } else {
        s16 q[3];
        memcpy(q, v + l->pos_at, 6);
        out[0] = q[0] * (1.0f / 32768.0f), out[1] = q[1] * (1.0f / 32768.0f), out[2] = q[2] * (1.0f / 32768.0f);
    }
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
    if (l->color == 7) {
        for (i = 0; i < 4; i++) {
            m[l->color_at + i] = (u8)(((u32)a[l->color_at + i] + b[l->color_at + i] + 1) >> 1);
        }
    } else if (l->color == 4) {
        u16 x, y, r;
        memcpy(&x, a + l->color_at, 2);
        memcpy(&y, b + l->color_at, 2);
        r = (u16)(((((x & 0x1F) + (y & 0x1F) + 1) >> 1) & 0x1F) | (((((x >> 5) & 0x3F) + ((y >> 5) & 0x3F) + 1) >> 1) << 5) |
                  (((((x >> 11) & 0x1F) + ((y >> 11) & 0x1F) + 1) >> 1) << 11));
        memcpy(m + l->color_at, &r, 2);
    }
    if (l->normal == 1) {
        for (i = 0; i < 3; i++) {
            m[l->normal_at + i] = (u8)(s8)(((s32)(s8)a[l->normal_at + i] + (s8)b[l->normal_at + i]) / 2);
        }
    } else if (l->normal == 3) {
        for (i = 0; i < 3; i++) {
            f32 x, y, r;
            memcpy(&x, a + l->normal_at + 4 * i, 4);
            memcpy(&y, b + l->normal_at + 4 * i, 4);
            r = (x + y) * 0.5f;
            memcpy(m + l->normal_at + 4 * i, &r, 4);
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
 * The block's list
 * ------------------------------------------------------------------------- */

typedef struct {
    u32 vtype;
    const u8 *verts;
    const u8 *indices;
    int prims;
    u32 prim_type[8], prim_count[8];
    u32 vert_count; /* the highest index plus one */
    u32 tri_count;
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
            u32 type = (arg >> 16) & 7, count = arg & 0xFFFF;
            if (s->prims == 8 || (type != GU_TRIANGLES && type != GU_TRIANGLE_STRIP && type != GU_TRIANGLE_FAN)) {
                return 0;
            }
            s->prim_type[s->prims] = type;
            s->prim_count[s->prims] = count;
            s->tri_count += count < 3 ? 0 : type == GU_TRIANGLES ? count / 3 : count - 2;
            total += count;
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
    return s->vert_count <= CUT_MAX_VERTICES;
}

/* Runs the code after the arguments for every triangle a b c of the block,
 * in drawing order (winding kept). */
#define FOR_EACH_TRIANGLE(s, a, b, c, ...)                                                                            \
    do {                                                                                                              \
        u32 first_ = 0;                                                                                               \
        int p_;                                                                                                       \
        for (p_ = 0; p_ < (s)->prims; p_++) {                                                                         \
            u32 type_ = (s)->prim_type[p_], count_ = (s)->prim_count[p_], k_;                                         \
            for (k_ = 0; k_ + 2 < count_; k_ += type_ == GU_TRIANGLES ? 3 : 1) {                                      \
                if (type_ == GU_TRIANGLES) {                                                                          \
                    a = index_at(s, first_ + k_), b = index_at(s, first_ + k_ + 1), c = index_at(s, first_ + k_ + 2); \
                } else if (type_ == GU_TRIANGLE_STRIP) {                                                              \
                    a = index_at(s, first_ + k_ + (k_ & 1)), b = index_at(s, first_ + k_ + 1 - (k_ & 1));             \
                    c = index_at(s, first_ + k_ + 2);                                                                 \
                } else {                                                                                              \
                    a = index_at(s, first_), b = index_at(s, first_ + k_ + 1), c = index_at(s, first_ + k_ + 2);      \
                }                                                                                                     \
                __VA_ARGS__;                                                                                          \
            }                                                                                                         \
            first_ += count_;                                                                                         \
        }                                                                                                             \
    } while (0)

/* ---------------------------------------------------------------------------
 * What the GE drops
 * ------------------------------------------------------------------------- */

/* A vertex in view space (for lengths) and clip space (for the GE's test). */
typedef struct {
    f32 v[3];
    f32 c[4];
} Projected;

static Projected projected[CUT_MAX_VERTICES];
static f32 limits[4]; /* x0, x1, y0, y1: normalised coordinates the GE keeps */

static int outside(f32 x, f32 y, f32 w) {
    return x < limits[0] * w || x > limits[1] * w || y < limits[2] * w || y > limits[3] * w;
}

/* Whether the GE would drop the triangle: one of its corners in front of
 * the near plane, or a point where an edge crosses it, outside the limits. */
static int dropped(const Projected *a, const Projected *b, const Projected *c) {
    const Projected *t[3] = {a, b, c};
    f32 d[3];
    int i, in = 0;
    for (i = 0; i < 3; i++) {
        d[i] = t[i]->c[2] + t[i]->c[3]; /* >= 0: in front of the near plane */
        in += d[i] >= 0.0f;
    }
    if (in == 0) {
        return 0; /* wholly behind the near plane: clipped away */
    }
    for (i = 0; i < 3; i++) {
        const Projected *p = t[i], *q = t[(i + 1) % 3];
        f32 dp = d[i], dq = d[(i + 1) % 3];
        if (dp >= 0.0f && outside(p->c[0], p->c[1], p->c[3])) {
            return 1;
        }
        if ((dp >= 0.0f) != (dq >= 0.0f)) {
            f32 s = dp / (dp - dq);
            f32 x = p->c[0] + (q->c[0] - p->c[0]) * s, y = p->c[1] + (q->c[1] - p->c[1]) * s;
            f32 w = p->c[3] + (q->c[3] - p->c[3]) * s;
            if (w <= 0.0f || outside(x, y, w)) {
                return 1;
            }
        }
    }
    return 0;
}

/* Whether the triangle lies wholly beyond one side of the view (or behind
 * the near plane): nothing of it shows, dropped or not. */
static int offscreen(const Projected *a, const Projected *b, const Projected *c) {
    const Projected *t[3] = {a, b, c};
    int i, out[5] = {0, 0, 0, 0, 0};
    for (i = 0; i < 3; i++) {
        const f32 *q = t[i]->c;
        out[0] += q[0] > q[3];
        out[1] += q[0] < -q[3];
        out[2] += q[1] > q[3];
        out[3] += q[1] < -q[3];
        out[4] += q[2] + q[3] < 0.0f;
    }
    return out[0] == 3 || out[1] == 3 || out[2] == 3 || out[3] == 3 || out[4] == 3;
}

static f32 longest2(const Projected *a, const Projected *b, const Projected *c) {
    f32 m = 0.0f;
    const Projected *t[3] = {a, b, c};
    int i, k;
    for (i = 0; i < 3; i++) {
        const Projected *p = t[i], *q = t[(i + 1) % 3];
        f32 l = 0.0f;
        for (k = 0; k < 3; k++) {
            l += (p->v[k] - q->v[k]) * (p->v[k] - q->v[k]);
        }
        m = l > m ? l : m;
    }
    return m;
}

static void halfway(const Projected *a, const Projected *b, Projected *m) {
    int k;
    for (k = 0; k < 3; k++) {
        m->v[k] = (a->v[k] + b->v[k]) * 0.5f;
    }
    for (k = 0; k < 4; k++) {
        m->c[k] = (a->c[k] + b->c[k]) * 0.5f;
    }
}

/* ---------------------------------------------------------------------------
 * Cutting
 * ------------------------------------------------------------------------- */

typedef struct {
    const Layout *l;
    u8 *out; /* pieces' vertices; NULL: count only */
    u32 pieces;
} Pieces;

/* The triangle (vertex records ra rb rc, projected pa pb pc) as pieces:
 * halved across its longest edge while the GE would drop it. */
static void cut(Pieces *c, const u8 *ra, const u8 *rb, const u8 *rc, const Projected *pa, const Projected *pb,
                const Projected *pc, int depth) {
    f32 ab, bc, ca, l, m2;
    u8 rm[CUT_MAX_STRIDE];
    Projected pm;
    if (depth > 0 && offscreen(pa, pb, pc)) {
        return; /* a piece out of sight: not drawn */
    }
    m2 = longest2(pa, pb, pc);
    if (depth >= CUT_MAX_DEPTH || m2 < CUT_MIN_EDGE * CUT_MIN_EDGE || (depth > 0 && !dropped(pa, pb, pc))) {
        if (c->out != NULL) {
            u32 s = (u32)c->l->stride;
            memcpy(c->out + (c->pieces * 3 + 0) * s, ra, s);
            memcpy(c->out + (c->pieces * 3 + 1) * s, rb, s);
            memcpy(c->out + (c->pieces * 3 + 2) * s, rc, s);
        }
        c->pieces++;
        return;
    }
    /* Rotate so that the longest edge is a-b. */
    {
        int k;
        ab = bc = ca = 0.0f;
        for (k = 0; k < 3; k++) {
            ab += (pa->v[k] - pb->v[k]) * (pa->v[k] - pb->v[k]);
            bc += (pb->v[k] - pc->v[k]) * (pb->v[k] - pc->v[k]);
            ca += (pc->v[k] - pa->v[k]) * (pc->v[k] - pa->v[k]);
        }
        l = ab > bc ? (ab > ca ? ab : ca) : (bc > ca ? bc : ca);
    }
    if (l == bc) {
        const u8 *rt = ra;
        const Projected *pt = pa;
        ra = rb, rb = rc, rc = rt;
        pa = pb, pb = pc, pc = pt;
    } else if (l == ca) {
        const u8 *rt = rc;
        const Projected *pt = pc;
        rc = rb, rb = ra, ra = rt;
        pc = pb, pb = pa, pa = pt;
    }
    midpoint(c->l, ra, rb, rm);
    halfway(pa, pb, &pm);
    cut(c, ra, rm, rc, pa, &pm, pc, depth + 1);
    cut(c, rm, rb, rc, &pm, pb, pc, depth + 1);
}

/* ---------------------------------------------------------------------------
 * The draw
 * ------------------------------------------------------------------------- */

static int near_camera(const PspGeList *h, f32 (*mv)[4]) {
    const f32 *sphere = (const f32 *)((const u8 *)h + GE_LIST_BOUNDS_AT);
    f32 depth, scale, r, c;
    /* The sphere in view space (GX's camera looks down -z). */
    depth = -(mv[2][0] * sphere[0] + mv[2][1] * sphere[1] + mv[2][2] * sphere[2] + mv[2][3]);
    scale = mv[0][0] * mv[0][0] + mv[1][0] * mv[1][0] + mv[2][0] * mv[2][0];
    c = mv[0][1] * mv[0][1] + mv[1][1] * mv[1][1] + mv[2][1] * mv[2][1];
    scale = c > scale ? c : scale;
    c = mv[0][2] * mv[0][2] + mv[1][2] * mv[1][2] + mv[2][2] * mv[2][2];
    scale = c > scale ? c : scale;
    r = sphere[3] * sqrtf(scale);
    return depth >= -r && depth <= r * CUT_NEAR_RADII + CUT_NEAR_UNITS;
}

/* Whether no triangle of the block can be dropped, from its bounding sphere
 * alone: every point of it in front of the camera and inside the GE's
 * coordinate limits once projected. Most blocks near the camera are, and this
 * spares projecting all their vertices. */
static int sphere_safe(const PspGeList *h, f32 (*mv)[4], const ScePspFMatrix4 *p, const f32 lim[4]) {
    const f32 *sphere = (const f32 *)((const u8 *)h + GE_LIST_BOUNDS_AT);
    f32 v[3], c[4], scale, t, r, rx, ry, rw, wmin, bx, by;
    int k;
    for (k = 0; k < 3; k++) {
        v[k] = mv[k][0] * sphere[0] + mv[k][1] * sphere[1] + mv[k][2] * sphere[2] + mv[k][3];
    }
    scale = mv[0][0] * mv[0][0] + mv[1][0] * mv[1][0] + mv[2][0] * mv[2][0];
    t = mv[0][1] * mv[0][1] + mv[1][1] * mv[1][1] + mv[2][1] * mv[2][1];
    scale = t > scale ? t : scale;
    t = mv[0][2] * mv[0][2] + mv[1][2] * mv[1][2] + mv[2][2] * mv[2][2];
    scale = t > scale ? t : scale;
    r = sphere[3] * sqrtf(scale);
    c[0] = p->x.x * v[0] + p->y.x * v[1] + p->z.x * v[2] + p->w.x;
    c[1] = p->x.y * v[0] + p->y.y * v[1] + p->z.y * v[2] + p->w.y;
    c[3] = p->x.w * v[0] + p->y.w * v[1] + p->z.w * v[2] + p->w.w;
    rx = r * sqrtf(p->x.x * p->x.x + p->y.x * p->y.x + p->z.x * p->z.x);
    ry = r * sqrtf(p->x.y * p->x.y + p->y.y * p->y.y + p->z.y * p->z.y);
    rw = r * sqrtf(p->x.w * p->x.w + p->y.w * p->y.w + p->z.w * p->z.w);
    wmin = c[3] - rw;
    if (wmin <= 1.0e-3f) {
        return 0; /* reaches the camera plane: the full test decides */
    }
    bx = (fabsf(c[0]) + rx) / wmin;
    by = (fabsf(c[1]) + ry) / wmin;
    return -bx >= lim[0] && bx <= lim[1] && -by >= lim[2] && by <= lim[3];
}

int psp_gx_cut_draw(const PspGeList *h, f32 (*mv)[4], f32 (*model)[4]) {
    const ScePspFMatrix4 *proj;
    Source s;
    Layout l;
    Pieces count, out;
    u32 i, a, b, c, drops = 0, kept, vtype;
    u16 *indices;
    u8 *pieces;
    static u8 drop_mark[4096];

    if (ring == NULL || !(h->flags & GE_LIST_CUTTABLE) || !near_camera(h, mv)) {
        return 0;
    }
    proj = psp_gx_world_projection(limits);
    if (proj != NULL && sphere_safe(h, mv, proj, limits)) {
        return 0;
    }
    stat_near++;
    if (proj == NULL || !read_source(h, &s) || !read_layout(s.vtype, &l) || s.tri_count > sizeof(drop_mark)) {
        return 0;
    }
    /* Every vertex as the GE sees it: view space through the model matrix,
     * clip space through the projection (the GE's layout: column vectors). */
    for (i = 0; i < s.vert_count; i++) {
        f32 p[3];
        Projected *q = &projected[i];
        int r;
        ge_position(&l, s.verts + i * (u32)l.stride, p);
        for (r = 0; r < 3; r++) {
            q->v[r] = model[r][0] * p[0] + model[r][1] * p[1] + model[r][2] * p[2] + model[r][3];
        }
        q->c[0] = proj->x.x * q->v[0] + proj->y.x * q->v[1] + proj->z.x * q->v[2] + proj->w.x;
        q->c[1] = proj->x.y * q->v[0] + proj->y.y * q->v[1] + proj->z.y * q->v[2] + proj->w.y;
        q->c[2] = proj->x.z * q->v[0] + proj->y.z * q->v[1] + proj->z.z * q->v[2] + proj->w.z;
        q->c[3] = proj->x.w * q->v[0] + proj->y.w * q->v[1] + proj->z.w * q->v[2] + proj->w.w;
    }
    /* The big triangles the GE would drop. */
    i = 0;
    memset(&count, 0, sizeof(count));
    count.l = &l;
    FOR_EACH_TRIANGLE(&s, a, b, c, {
        const Projected *pa = &projected[a], *pb = &projected[b], *pc = &projected[c];
        drop_mark[i] = longest2(pa, pb, pc) > CUT_BIG_EDGE * CUT_BIG_EDGE && dropped(pa, pb, pc) &&
                       !offscreen(pa, pb, pc);
        if (drop_mark[i]) {
            drops++;
            cut(&count, s.verts + a * (u32)l.stride, s.verts + b * (u32)l.stride, s.verts + c * (u32)l.stride, pa,
                pb, pc, 0);
        }
        i++;
    });
    if (drops == 0) {
        return 0;
    }
    if (count.pieces * 3 > 0xFFFF) {
        stat_full++;
        return 0;
    }
    kept = s.tri_count - drops;
    indices = (u16 *)ring_take(kept * 6 + 16);
    pieces = ring_take(count.pieces * 3 * (u32)l.stride);
    if (indices == NULL || pieces == NULL) {
        stat_full++;
        return 0;
    }
    /* The block's other triangles, then the pieces. */
    i = 0;
    {
        u32 n = 0;
        memset(&out, 0, sizeof(out));
        out.l = &l;
        out.out = pieces;
        FOR_EACH_TRIANGLE(&s, a, b, c, {
            if (drop_mark[i]) {
                cut(&out, s.verts + a * (u32)l.stride, s.verts + b * (u32)l.stride, s.verts + c * (u32)l.stride,
                    &projected[a], &projected[b], &projected[c], 0);
            } else {
                indices[n] = (u16)a, indices[n + 1] = (u16)b, indices[n + 2] = (u16)c;
                n += 3;
            }
            i++;
        });
    }
    sceKernelDcacheWritebackRange(indices, kept * 6);
    sceKernelDcacheWritebackRange(pieces, out.pieces * 3 * (u32)l.stride);
    vtype = s.vtype & ~(3u << 11);
    if (kept != 0) {
        sceGuDrawArray(GU_TRIANGLES, (int)(vtype | GU_INDEX_16BIT), (int)(kept * 3), indices, s.verts);
    }
    sceGuDrawArray(GU_TRIANGLES, (int)vtype, (int)(out.pieces * 3), NULL, pieces);
    stat_cut_blocks++;
    stat_dropped += drops;
    stat_pieces += out.pieces;
    return 1;
}

/* ---------------------------------------------------------------------------
 * Immediate-mode primitives (gx_draw.c): the models the CPU draws vertex by
 * vertex (chunk models, the Dragon arena's ground among them) never go
 * through the blocks above. The GE drops a triangle of theirs whole as it
 * would a block's, and draws the rest of the primitive: so the primitive
 * draws as it is, and each triangle it would drop is drawn again as pieces.
 * Only triangles with an edge longer than CUT_BIG_EDGE (in view space) are
 * looked at, which most models have none of.
 * ------------------------------------------------------------------------- */

static void project_vertex(const Layout *l, const u8 *v, f32 (*mv)[4], const ScePspFMatrix4 *p, Projected *q) {
    f32 pos[3];
    int r;
    ge_position(l, v, pos);
    for (r = 0; r < 3; r++) {
        q->v[r] = mv[r][0] * pos[0] + mv[r][1] * pos[1] + mv[r][2] * pos[2] + mv[r][3];
    }
    q->c[0] = p->x.x * q->v[0] + p->y.x * q->v[1] + p->z.x * q->v[2] + p->w.x;
    q->c[1] = p->x.y * q->v[0] + p->y.y * q->v[1] + p->z.y * q->v[2] + p->w.y;
    q->c[2] = p->x.z * q->v[0] + p->y.z * q->v[1] + p->z.z * q->v[2] + p->w.z;
    q->c[3] = p->x.w * q->v[0] + p->y.w * q->v[1] + p->z.w * q->v[2] + p->w.w;
}

static f32 edge2(const Layout *l, const u8 *a, const u8 *b) {
    f32 pa[3], pb[3], d = 0.0f;
    int k;
    ge_position(l, a, pa);
    ge_position(l, b, pb);
    for (k = 0; k < 3; k++) {
        d += (pa[k] - pb[k]) * (pa[k] - pb[k]);
    }
    return d;
}

int psp_gx_cut_immediate(int ge_prim, const void *verts, int count, u32 vtype, f32 (*mv)[4]) {
    const ScePspFMatrix4 *proj;
    const u8 *v = (const u8 *)verts;
    Layout l;
    f32 scale, t, big2;
    int k, tris, drawn = 0;
    if (ring == NULL || count < 3 ||
        !(ge_prim == GU_TRIANGLES || ge_prim == GU_TRIANGLE_STRIP || ge_prim == GU_TRIANGLE_FAN) ||
        !read_layout(vtype & 0x1FFFu, &l)) {
        return 0;
    }
    /* model space to view space scale, to compare edges in model space */
    scale = mv[0][0] * mv[0][0] + mv[1][0] * mv[1][0] + mv[2][0] * mv[2][0];
    t = mv[0][1] * mv[0][1] + mv[1][1] * mv[1][1] + mv[2][1] * mv[2][1];
    scale = t > scale ? t : scale;
    t = mv[0][2] * mv[0][2] + mv[1][2] * mv[1][2] + mv[2][2] * mv[2][2];
    scale = t > scale ? t : scale;
    if (scale <= 0.0f) {
        return 0;
    }
    big2 = CUT_BIG_EDGE * CUT_BIG_EDGE / scale;
    proj = NULL;
    tris = ge_prim == GU_TRIANGLES ? count / 3 : count - 2;
    for (k = 0; k < tris; k++) {
        const u8 *ra, *rb, *rc;
        Projected pa, pb, pc;
        Pieces c;
        u8 *out;
        if (ge_prim == GU_TRIANGLES) {
            ra = v + (3 * k) * l.stride, rb = v + (3 * k + 1) * l.stride, rc = v + (3 * k + 2) * l.stride;
        } else if (ge_prim == GU_TRIANGLE_STRIP) {
            /* odd triangles turn the other way: keep their winding */
            ra = v + (k + (k & 1)) * l.stride, rb = v + (k + 1 - (k & 1)) * l.stride, rc = v + (k + 2) * l.stride;
        } else {
            ra = v, rb = v + (k + 1) * l.stride, rc = v + (k + 2) * l.stride;
        }
        if (edge2(&l, ra, rb) <= big2 && edge2(&l, rb, rc) <= big2 && edge2(&l, rc, ra) <= big2) {
            continue;
        }
        if (proj == NULL) {
            proj = psp_gx_world_projection(limits);
            if (proj == NULL) {
                return drawn;
            }
        }
        project_vertex(&l, ra, mv, proj, &pa);
        project_vertex(&l, rb, mv, proj, &pb);
        project_vertex(&l, rc, mv, proj, &pc);
        if (!dropped(&pa, &pb, &pc) || offscreen(&pa, &pb, &pc)) {
            continue;
        }
        memset(&c, 0, sizeof(c));
        c.l = &l;
        cut(&c, ra, rb, rc, &pa, &pb, &pc, 0);
        if (c.pieces == 0 || c.pieces * 3 > 0xFFFF) {
            continue;
        }
        out = ring_take(c.pieces * 3 * (u32)l.stride);
        if (out == NULL) {
            stat_full++;
            continue;
        }
        c.out = out;
        c.pieces = 0;
        cut(&c, ra, rb, rc, &pa, &pb, &pc, 0);
        sceKernelDcacheWritebackRange(out, c.pieces * 3 * (u32)l.stride);
        sceGuDrawArray(GU_TRIANGLES, (int)vtype, (int)(c.pieces * 3), NULL, out);
        stat_dropped++;
        stat_pieces += c.pieces;
        drawn++;
    }
    return drawn;
}
