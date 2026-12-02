/* Dolphin SDK GX drawing on the PSP's GE.
 *
 * Vertices: GX takes a stream of attribute data, described by the vertex
 * descriptor (which attributes, direct or indexed: GXSetVtxDesc) and one of
 * eight attribute formats (component counts, types, fixed-point fractions:
 * GXSetVtxAttrFmt), from immediate writes after GXBegin (GXVert.h sends them
 * here as psp_gx_put*) and from display lists. The bytes are collected in the
 * FIFO's big-endian order; each completed vertex is decoded into the GE's
 * format (float texture coordinates, 8888 colour, float normal and position)
 * in vertex memory, and the primitive is drawn when GXBegin's count is in.
 * Quads become triangle pairs. Indexed attributes read GXSetArray's arrays,
 * which, like display lists, are data GX hardware reads: big-endian.
 *
 * Transforms: GX's current position matrix is the GE's model matrix, with an
 * identity view matrix (the projection is set in gx.c). Vertices with their
 * own matrix index (skinning) are transformed here instead, and drawn with an
 * identity model matrix. Texture coordinates come from the first texture
 * coordinate generation, computed here, matrix and all.
 *
 * Colour: the vertex colour, or channel 0's material colour, is the GE's
 * material (sceGuColorMaterial); lighting follows channel 0. The TEV, GX's
 * programmable combiner, is reduced to what its first stage does with the
 * texture: modulate, replace, decal, blend, or no texture at all.
 *
 * Converted models: the resource converter turns Ginja models' display
 * lists into GE display lists (psp_resources/formats/ginja.py), each a
 * PspGeList block. GXCallDisplayList calls such a block with sceGuCallList
 * after setting up what the GX state says about it: texture, lighting,
 * material colour, and the texture coordinate generation, which the GE does
 * itself here (texture matrix, scale, the model's texture scroll offset). */

#include "psp_profile.h"
#include <math.h>
#include <string.h>

#include <pspgu.h>
#include <psputils.h>

#include <dolphin/gx.h>
#include <dolphin/os.h>

#include "gx_internal.h"

#define MAX_ATTR 26 /* GX_VA_MAX_ATTR */
#define NUM_FORMATS 8
#define MAX_TEXGENS 8
#define MAX_STAGES 16
#define MAX_VERTEX_BYTES 128

/* The GE vertex every GX vertex becomes. */
typedef struct {
    f32 u, v;
    u32 color;
    f32 nx, ny, nz;
    f32 x, y, z;
} GeVertex;

#define GE_VERTEX_TYPE (GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_NORMAL_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_3D)

typedef struct {
    u8 count; /* GXCompCnt */
    u8 type;  /* GXCompType */
    u8 frac;
} AttrFormat;

typedef struct {
    u8 func;  /* GXTexGenType */
    u8 src;   /* GXTexGenSrc */
    u8 mtx;   /* GX_TEXMTX0.. or GX_IDENTITY */
} TexGen;

typedef struct {
    u8 coord, map, color;
    u8 mode;           /* GXSetTevOp, or 0xFF for GXSetTevColorIn */
    u8 in[4];          /* GXSetTevColorIn */
} TevStage;

static u8 vcd[MAX_ATTR];
static AttrFormat vat[NUM_FORMATS][MAX_ATTR];
static const u8 *arrays[MAX_ATTR];
static u8 strides[MAX_ATTR];

static f32 pos_mtx[10][3][4];
/* Position matrices that load_screen_space_matrix loaded: vertices drawn
 * with them are (x, y, 1) scaled, x and y in the 640x480 layout. */
static u8 pos_screen_space[10];
static f32 nrm_mtx[10][3][4];
static f32 tex_mtx[10][3][4];
static u8 tex_mtx_rows[10];
static int current_mtx;

static TexGen texgens[MAX_TEXGENS];
static int num_texgens;
static TevStage stages[MAX_STAGES];
static int num_stages = 1;

/* The primitive being collected. */
static struct {
    int active;
    u8 prim, fmt;
    u16 remaining;      /* vertices still to come */
    u16 total;
    u32 vertex_bytes;   /* bytes of one vertex in the stream */
    u8 pending[MAX_VERTEX_BYTES + 4];
    u32 pending_len;
    GeVertex *out;
    int out_count, out_capacity;
    int matrix_per_vertex;
    GeVertex quad[4];
    int quad_len;
} prim;

static const ScePspFMatrix4 identity = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};

/* GE state a converted model's draw changes that drawing from the CPU-built
 * vertices assumes: the texture mapping (coordinates as given, scale 1,
 * offset 0), and the material taken from the vertex colour. */
static int ge_texture_state_dirty = 1;
static void forget_model(void);
static int ge_material_state_dirty;
u32 psp_gx_state_gen;
/* call_ge_list's record of the state it last set up (ge_list_state_valid: no
 * other draw has changed the GE's state since). */
static int ge_list_state_valid;
/* The blend, alpha test and depth settings last asked for (the deferred
 * draws keep them). */
static u32 cur_blend[4] = {GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR};
static u32 cur_alpha[5] = {GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0};
static u32 cur_z[3] = {GX_TRUE, GX_LEQUAL, GX_TRUE};
static int defer_active, defer_bypass, defer_replaying;

/* ---------------------------------------------------------------------------
 * Vertex description
 * ------------------------------------------------------------------------- */

/* Each format's decode plan (build_plan) stays valid until the vertex
 * description or that format changes. */
static u8 plan_valid[NUM_FORMATS];

static void invalidate_plans(void) {
    memset(plan_valid, 0, sizeof(plan_valid));
}

void GXClearVtxDesc(void) {
    int a;
    for (a = 0; a < MAX_ATTR; a++) {
        if (vcd[a] != GX_NONE) {
            memset(vcd, 0, sizeof(vcd));
            invalidate_plans();
            return;
        }
    }
}

void GXSetVtxDesc(GXAttr attr, GXAttrType type) {
    if (attr == GX_VA_NBT) {
        attr = GX_VA_NRM;
    }
    if ((u32)attr < MAX_ATTR && vcd[attr] != (u8)type) {
        vcd[attr] = (u8)type;
        invalidate_plans();
    }
}

void GXSetVtxAttrFmt(GXVtxFmt vtxfmt, GXAttr attr, GXCompCnt cnt, GXCompType type, u8 frac) {
    if ((u32)vtxfmt >= NUM_FORMATS) {
        return;
    }
    if (attr == GX_VA_NBT) {
        attr = GX_VA_NRM;
        cnt = GX_NRM_NBT;
    }
    if ((u32)attr < MAX_ATTR) {
        AttrFormat *f = &vat[vtxfmt][attr];
        if (f->count != (u8)cnt || f->type != (u8)type || f->frac != frac) {
            f->count = (u8)cnt;
            f->type = (u8)type;
            f->frac = frac;
            plan_valid[vtxfmt] = 0;
        }
    }
}

void GXSetArray(GXAttr attr, const void *data, u8 stride) {
    if (attr == GX_VA_NBT) {
        attr = GX_VA_NRM;
    }
    if ((u32)attr < MAX_ATTR) {
        arrays[attr] = (const u8 *)data;
        strides[attr] = stride;
    }
}

void GXInvalidateVtxCache(void) {
}

static int comp_size(u8 type) {
    switch (type) {
    case GX_U8:
    case GX_S8:
        return 1;
    case GX_U16:
    case GX_S16:
        return 2;
    default:
        return 4;
    }
}

static int color_size(u8 type) {
    switch (type) {
    case GX_RGB565:
    case GX_RGBA4:
        return 2;
    case GX_RGB8:
    case GX_RGBA6:
        return 3;
    default:
        return 4;
    }
}

/* Bytes of one attribute's data (in an array, or direct in the stream). */
static int element_size(int attr, const AttrFormat *f) {
    switch (attr) {
    case GX_VA_POS:
        return comp_size(f->type) * (f->count == GX_POS_XY ? 2 : 3);
    case GX_VA_NRM:
        return comp_size(f->type) * (f->count == GX_NRM_XYZ ? 3 : 9);
    case GX_VA_CLR0:
    case GX_VA_CLR1:
        return color_size(f->type);
    default:
        if (attr >= GX_VA_TEX0 && attr <= GX_VA_TEX7) {
            return comp_size(f->type) * (f->count == GX_TEX_S ? 1 : 2);
        }
        return 1; /* matrix indices */
    }
}

/* ---------------------------------------------------------------------------
 * Decoding (big-endian, as GX reads it)
 * ------------------------------------------------------------------------- */

static u16 be16(const u8 *p) {
    return (u16)(p[0] << 8 | p[1]);
}

static u32 be32(const u8 *p) {
    return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

static f32 read_comp(const u8 *p, u8 type, f32 scale) {
    switch (type) {
    case GX_U8:
        return p[0] * scale;
    case GX_S8:
        return (s8)p[0] * scale;
    case GX_U16:
        return be16(p) * scale;
    case GX_S16:
        return (s16)be16(p) * scale;
    default: {
        union {
            u32 u;
            f32 f;
        } v;
        v.u = be32(p);
        return v.f;
    }
    }
}

static f32 frac_scale(u8 frac) {
    return 1.0f / (f32)(1u << frac);
}

static u8 expand_bits(u32 v, int bits) {
    return (u8)(bits >= 8 ? v : (v << (8 - bits)) | (v >> (2 * bits - 8 > 0 ? 2 * bits - 8 : 0)));
}

static u32 read_color(const u8 *p, u8 type) {
    u32 r, g, b, a = 255, v;
    switch (type) {
    case GX_RGB565:
        v = be16(p);
        r = expand_bits((v >> 11) & 31, 5);
        g = expand_bits((v >> 5) & 63, 6);
        b = expand_bits(v & 31, 5);
        break;
    case GX_RGB8:
        r = p[0], g = p[1], b = p[2];
        break;
    case GX_RGBX8:
        r = p[0], g = p[1], b = p[2];
        break;
    case GX_RGBA4:
        v = be16(p);
        r = ((v >> 12) & 15) * 17, g = ((v >> 8) & 15) * 17, b = ((v >> 4) & 15) * 17, a = (v & 15) * 17;
        break;
    case GX_RGBA6:
        v = (u32)p[0] << 16 | (u32)p[1] << 8 | p[2];
        r = expand_bits((v >> 18) & 63, 6), g = expand_bits((v >> 12) & 63, 6);
        b = expand_bits((v >> 6) & 63, 6), a = expand_bits(v & 63, 6);
        break;
    default: /* RGBA8 */
        r = p[0], g = p[1], b = p[2], a = p[3];
        break;
    }
    return r | g << 8 | b << 16 | a << 24;
}

static void transform_point(f32 m[3][4], const f32 in[3], f32 out[3]) {
    int i;
    for (i = 0; i < 3; i++) {
        out[i] = m[i][0] * in[0] + m[i][1] * in[1] + m[i][2] * in[2] + m[i][3];
    }
}

static void transform_dir(f32 m[3][4], const f32 in[3], f32 out[3]) {
    int i;
    for (i = 0; i < 3; i++) {
        out[i] = m[i][0] * in[0] + m[i][1] * in[1] + m[i][2] * in[2];
    }
}

/* A format's attributes in stream order, with where each one's data starts
 * in a vertex and the scale its fixed-point components take. */
typedef struct {
    u8 attr, mode, offset, pad;
    f32 scale;
} PlanEntry;

typedef struct {
    u8 count;
    u8 bytes;
    /* The 2D shape (decode_fast): direct float XYZ position, then optional
     * direct RGBA8 colour and direct float ST texture coordinates, nothing
     * else; colour and texture offsets, 0 when absent. */
    u8 fast, fast_color, fast_tex;
    PlanEntry entry[MAX_ATTR];
} DecodePlan;

static DecodePlan plans[NUM_FORMATS];

static f32 read_f32(const u8 *p) {
    union {
        u32 u;
        f32 f;
    } v;
    v.u = be32(p);
    return v.f;
}

static const DecodePlan *get_plan(int fmt) {
    DecodePlan *pl = &plans[fmt];
    u32 offset = 0;
    int a;
    if (plan_valid[fmt]) {
        return pl;
    }
    pl->count = 0;
    for (a = 0; a <= GX_VA_TEX7; a++) {
        const AttrFormat *f = &vat[fmt][a];
        PlanEntry *e;
        if (vcd[a] == GX_NONE) {
            continue;
        }
        e = &pl->entry[pl->count++];
        e->attr = (u8)a;
        e->mode = vcd[a];
        e->offset = (u8)offset;
        e->scale = 1.0f;
        if (a == GX_VA_POS || (a >= GX_VA_TEX0 && a <= GX_VA_TEX7)) {
            e->scale = f->type == GX_F32 ? 1.0f : frac_scale(f->frac);
        } else if (a == GX_VA_NRM) {
            e->scale = f->type == GX_S8 ? 1.0f / 64 : f->type == GX_S16 ? 1.0f / 16384 : 1.0f;
        }
        if (a < GX_VA_POS) {
            offset += 1;
        } else if (vcd[a] == GX_DIRECT) {
            offset += (u32)element_size(a, f);
        } else {
            offset += vcd[a] == GX_INDEX8 ? 1 : 2;
        }
    }
    pl->bytes = (u8)(offset <= 255 ? offset : 255);
    pl->fast = 0;
    pl->fast_color = pl->fast_tex = 0;
    if (pl->count >= 1 && pl->entry[0].attr == GX_VA_POS && pl->entry[0].mode == GX_DIRECT &&
        vat[fmt][GX_VA_POS].type == GX_F32 && vat[fmt][GX_VA_POS].count == GX_POS_XYZ) {
        int k, ok = 1;
        for (k = 1; k < pl->count && ok; k++) {
            const PlanEntry *e = &pl->entry[k];
            const AttrFormat *f = &vat[fmt][e->attr];
            if (e->mode != GX_DIRECT) {
                ok = 0;
            } else if (e->attr == GX_VA_CLR0 && f->type == GX_RGBA8) {
                pl->fast_color = e->offset;
            } else if (e->attr == GX_VA_TEX0 && f->type == GX_F32 && f->count == GX_TEX_ST) {
                pl->fast_tex = e->offset;
            } else {
                ok = 0;
            }
        }
        pl->fast = (u8)ok;
    }
    plan_valid[fmt] = 1;
    return pl;
}

/* decode_vertex for the 2D shape, when the first texture coordinate
 * generation is absent or copies TEX0 through the identity. */
static int fast_texgen(void) {
    return num_texgens == 0 || (texgens[0].src == GX_TG_TEX0 && texgens[0].mtx == GX_IDENTITY);
}

static void decode_fast(const u8 *p, const DecodePlan *pl, GeVertex *v) {
    u32 color;
    v->x = read_f32(p);
    v->y = read_f32(p + 4);
    v->z = read_f32(p + 8);
    v->nx = v->ny = 0.0f;
    v->nz = 1.0f;
    if (num_texgens > 0 && pl->fast_tex != 0) {
        v->u = read_f32(p + pl->fast_tex);
        v->v = read_f32(p + pl->fast_tex + 4);
    } else {
        v->u = v->v = 0.0f;
    }
    if (psp_gx_channel.num_chans == 0) {
        color = 0xFFFFFFFF;
    } else if (pl->fast_color == 0 || !psp_gx_channel.mat_from_vertex) {
        color = psp_gx_color(psp_gx_channel.mat_color);
    } else {
        const u8 *c = p + pl->fast_color;
        color = (u32)c[0] | (u32)c[1] << 8 | (u32)c[2] << 16 | (u32)c[3] << 24;
    }
    v->color = color;
}

/* One vertex from the stream bytes in `p`. */
static void decode_vertex(const u8 *p, int fmt, GeVertex *v) {
    f32 pos[3] = {0, 0, 0}, nrm[3] = {0, 0, 1}, tex[MAX_TEXGENS][2];
    int have_color = 0, have_nrm = 0, a, k, mtx_index = -1;
    u32 color = 0xFFFFFFFF;
    const DecodePlan *pl = get_plan(fmt);
    if (num_texgens > 0 && texgens[0].src >= GX_TG_TEX0 && texgens[0].src < GX_TG_TEX0 + MAX_TEXGENS) {
        tex[texgens[0].src - GX_TG_TEX0][0] = tex[texgens[0].src - GX_TG_TEX0][1] = 0.0f;
    }
    for (k = 0; k < pl->count; k++) {
        const PlanEntry *pe = &pl->entry[k];
        const AttrFormat *f = &vat[fmt][pe->attr];
        const u8 *e = p + pe->offset;
        a = pe->attr;
        if (a < GX_VA_POS) {
            if (a == GX_VA_PNMTXIDX) {
                mtx_index = *e / 3;
            }
            continue;
        }
        if (pe->mode != GX_DIRECT) {
            u32 index = pe->mode == GX_INDEX8 ? *e : be16(e);
            if (arrays[a] == NULL) {
                continue;
            }
            e = arrays[a] + index * strides[a];
        }
        if (a == GX_VA_POS && f->type == GX_F32) {
            pos[0] = read_f32(e);
            pos[1] = read_f32(e + 4);
            if (f->count != GX_POS_XY) {
                pos[2] = read_f32(e + 8);
            }
        } else if (a >= GX_VA_TEX0 && f->type == GX_F32) {
            int t = a - GX_VA_TEX0;
            tex[t][0] = read_f32(e);
            tex[t][1] = f->count != GX_TEX_S ? read_f32(e + 4) : 0.0f;
        } else if (a == GX_VA_POS) {
            int n = f->count == GX_POS_XY ? 2 : 3, i, sz = comp_size(f->type);
            f32 s = pe->scale;
            for (i = 0; i < n; i++) {
                pos[i] = read_comp(e + i * sz, f->type, s);
            }
        } else if (a == GX_VA_NRM) {
            int i, sz = comp_size(f->type);
            f32 s = pe->scale;
            for (i = 0; i < 3; i++) {
                nrm[i] = read_comp(e + i * sz, f->type, s);
            }
            have_nrm = 1;
        } else if (a == GX_VA_CLR0) {
            color = read_color(e, f->type);
            have_color = 1;
        } else if (a >= GX_VA_TEX0) {
            int t = a - GX_VA_TEX0, sz = comp_size(f->type);
            f32 s = pe->scale;
            tex[t][0] = read_comp(e, f->type, s);
            tex[t][1] = f->count != GX_TEX_S ? read_comp(e + sz, f->type, s) : 0.0f;
        }
    }

    if (mtx_index >= 0 && mtx_index < 10) {
        f32 t[3];
        transform_point(pos_mtx[mtx_index], pos, t);
        memcpy(pos, t, sizeof(t));
        transform_dir(nrm_mtx[mtx_index], nrm, t);
        memcpy(nrm, t, sizeof(t));
        prim.matrix_per_vertex = 1;
    }

    /* The first texture coordinate generation. */
    v->u = v->v = 0.0f;
    if (num_texgens > 0) {
        const TexGen *g = &texgens[0];
        f32 in[4] = {0, 0, 1, 1}, s, t, q = 1.0f;
        if (g->src == GX_TG_POS) {
            in[0] = pos[0], in[1] = pos[1], in[2] = pos[2];
        } else if (g->src == GX_TG_NRM) {
            in[0] = nrm[0], in[1] = nrm[1], in[2] = nrm[2];
        } else if (g->src >= GX_TG_TEX0 && g->src < GX_TG_TEX0 + MAX_TEXGENS) {
            in[0] = tex[g->src - GX_TG_TEX0][0];
            in[1] = tex[g->src - GX_TG_TEX0][1];
        }
        if (g->mtx >= GX_TEXMTX0 && g->mtx < GX_IDENTITY) {
            f32(*m)[4] = tex_mtx[(g->mtx - GX_TEXMTX0) / 3];
            s = m[0][0] * in[0] + m[0][1] * in[1] + m[0][2] * in[2] + m[0][3] * in[3];
            t = m[1][0] * in[0] + m[1][1] * in[1] + m[1][2] * in[2] + m[1][3] * in[3];
            if (g->func == GX_TG_MTX3x4 && tex_mtx_rows[(g->mtx - GX_TEXMTX0) / 3] == 3) {
                q = m[2][0] * in[0] + m[2][1] * in[1] + m[2][2] * in[2] + m[2][3] * in[3];
            }
        } else {
            s = in[0];
            t = in[1];
        }
        if (q != 0.0f && q != 1.0f) {
            s /= q;
            t /= q;
        }
        v->u = s;
        v->v = t;
    }

    if (psp_gx_channel.num_chans == 0) {
        color = 0xFFFFFFFF;
    } else if (!have_color || !psp_gx_channel.mat_from_vertex) {
        color = psp_gx_color(psp_gx_channel.mat_color);
    }
    v->color = color;
    v->nx = nrm[0], v->ny = nrm[1], v->nz = nrm[2];
    v->x = pos[0], v->y = pos[1], v->z = pos[2];
    (void)have_nrm;
}

/* ---------------------------------------------------------------------------
 * State at draw time
 * ------------------------------------------------------------------------- */

static int tev_uses_texture(const TevStage *st, int *tfx) {
    int i, tex = 0, ras = 0;
    if (st->map == GX_TEXMAP_NULL) {
        return 0;
    }
    if (st->mode != 0xFF) {
        switch (st->mode) {
        case GX_MODULATE:
            *tfx = GU_TFX_MODULATE;
            return 1;
        case GX_DECAL:
            *tfx = GU_TFX_DECAL;
            return 1;
        case GX_BLEND:
            *tfx = GU_TFX_BLEND;
            return 1;
        case GX_REPLACE:
            *tfx = GU_TFX_REPLACE;
            return 1;
        default: /* GX_PASSCLR */
            return 0;
        }
    }
    /* d + lerp(a, b, c): what the inputs read decides. */
    for (i = 0; i < 4; i++) {
        tex |= st->in[i] == GX_CC_TEXC || st->in[i] == GX_CC_TEXA;
        ras |= st->in[i] == GX_CC_RASC || st->in[i] == GX_CC_RASA;
    }
    if (!tex) {
        return 0;
    }
    *tfx = ras ? GU_TFX_MODULATE : GU_TFX_REPLACE;
    return 1;
}

/* The material and texture-mapping state last sent to the GE, so draws
 * (hundreds of converted-model lists a frame) send only what changes. A new
 * list (psp_gx_state_epoch) makes it unknown again. */
static struct {
    u32 epoch;
    s8 valid, cm_known, mat_known, amb_known, map_known, map_coords;
    int color_material;
    u32 material, ambient;
    f32 su, sv, ou, ov;
} ge_sent;

static void ge_sent_check(void) {
    if (!ge_sent.valid || ge_sent.epoch != psp_gx_state_epoch) {
        memset(&ge_sent, 0, sizeof(ge_sent));
        ge_sent.valid = 1;
        ge_sent.epoch = psp_gx_state_epoch;
    }
}

static void send_color_material(int cm) {
    ge_sent_check();
    if (!ge_sent.cm_known || ge_sent.color_material != cm) {
        sceGuColorMaterial(cm);
        ge_sent.color_material = cm;
        ge_sent.cm_known = 1;
    }
}

static void send_material(u32 color) {
    ge_sent_check();
    if (!ge_sent.mat_known || ge_sent.material != color) {
        sceGuMaterial(GU_AMBIENT | GU_DIFFUSE, color);
        ge_sent.material = color;
        ge_sent.mat_known = 1;
    }
}

void psp_gx_send_ambient(u32 color) {
    ge_sent_check();
    if (!ge_sent.amb_known || ge_sent.ambient != color) {
        sceGuAmbient(color);
        ge_sent.ambient = color;
        ge_sent.amb_known = 1;
    }
}

/* Texture coordinates as given, scaled and offset. */
static void send_tex_coords(f32 su, f32 sv, f32 ou, f32 ov) {
    int force;
    ge_sent_check();
    force = !ge_sent.map_known;
    if (force || !ge_sent.map_coords) {
        sceGuTexMapMode(GU_TEXTURE_COORDS, 0, 0);
        ge_sent.map_known = 1;
        ge_sent.map_coords = 1;
    }
    if (force || ge_sent.su != su || ge_sent.sv != sv) {
        sceGuTexScale(su, sv);
        ge_sent.su = su;
        ge_sent.sv = sv;
    }
    if (force || ge_sent.ou != ou || ge_sent.ov != ov) {
        sceGuTexOffset(ou, ov);
        ge_sent.ou = ou;
        ge_sent.ov = ov;
    }
}

static void restore_cpu_state(void) {
    if (ge_texture_state_dirty) {
        send_tex_coords(1.0f, 1.0f, 0.0f, 0.0f);
        ge_texture_state_dirty = 0;
    }
    if (ge_material_state_dirty) {
        send_color_material(GU_AMBIENT | GU_DIFFUSE);
        psp_gx_send_ambient(psp_gx_color(psp_gx_channel.amb_color));
        ge_material_state_dirty = 0;
    }
}

/* What apply_state last sent, so it sends only changes. call_ge_list's
 * material and lighting changes and a new frame (psp_gx_state_epoch) make
 * it unknown again. */
static struct {
    u32 epoch;
    int valid;
    int textured, tfx, lit, light_mask;
} sent;

static void forget_sent_state(void) {
    sent.valid = 0;
}

static int apply_state(int has_normals) {
    int tfx = GU_TFX_MODULATE, i, textured = 0, lit = 0, mask = 0;
    const TevStage *st = &stages[0];
    if (!sent.valid || sent.epoch != psp_gx_state_epoch) {
        sent.valid = 1;
        sent.epoch = psp_gx_state_epoch;
        sent.textured = sent.tfx = sent.lit = sent.light_mask = -1;
    }
    if (psp_gx_experiment != 1 && tev_uses_texture(st, &tfx) && psp_gx_bind_texture(st->map)) {
        textured = 1;
        if (sent.textured != 1) {
            sceGuEnable(GU_TEXTURE_2D);
        }
        if (sent.tfx != tfx) {
            sceGuTexFunc(tfx, GU_TCC_RGBA);
            sent.tfx = tfx;
        }
    } else if (sent.textured != 0) {
        sceGuDisable(GU_TEXTURE_2D);
    }
    sent.textured = textured;
    if (psp_gx_channel.num_chans > 0 && psp_gx_channel.lighting && has_normals) {
        lit = 1;
        mask = psp_gx_channel.light_mask & 15;
        if (sent.lit != 1) {
            sceGuEnable(GU_LIGHTING);
        }
        if (sent.light_mask != mask) {
            for (i = 0; i < 4; i++) {
                if (mask & (1 << i)) {
                    sceGuEnable(GU_LIGHT0 + i);
                } else {
                    sceGuDisable(GU_LIGHT0 + i);
                }
            }
            sent.light_mask = mask;
        }
    } else if (sent.lit != 0) {
        sceGuDisable(GU_LIGHTING);
    }
    sent.lit = lit;
    return textured | lit << 1;
}

static int ge_primitive(u8 gx_prim) {
    switch (gx_prim) {
    case GX_TRIANGLESTRIP:
        return GU_TRIANGLE_STRIP;
    case GX_TRIANGLEFAN:
        return GU_TRIANGLE_FAN;
    case GX_LINES:
        return GU_LINES;
    case GX_LINESTRIP:
        return GU_LINE_STRIP;
    case GX_POINTS:
        return GU_POINTS;
    default: /* GX_TRIANGLES, and quads as triangles */
        return GU_TRIANGLES;
    }
}

/* The state a primitive draws with, as far as apply_state goes: two
 * primitives with the same key can be one GE draw. */
typedef struct {
    u32 texture[8];
    int tfx, textured, lit, light_mask, has_normals;
} DrawKey;

static void draw_key(DrawKey *k, int has_normals) {
    int tfx = GU_TFX_MODULATE;
    memset(k, 0, sizeof(*k));
    k->textured = tev_uses_texture(&stages[0], &tfx);
    if (k->textured) {
        k->tfx = tfx;
        psp_gx_texture_signature(stages[0].map, k->texture);
    }
    k->has_normals = has_normals;
    if (psp_gx_channel.num_chans > 0 && psp_gx_channel.lighting && has_normals) {
        k->lit = 1;
        k->light_mask = psp_gx_channel.light_mask & 15;
    }
}

/* The batch: primitives of one GE type, with one state, whose vertices sit
 * one after the other in vertex memory. */
static struct {
    int valid;
    int ge_prim;
    GeVertex *start;
    int count;
    DrawKey key;
} batch;

static u32 frame_draws, frame_prims; /* the memory report's draw counts (psp_gx_draw_stats) */

static void defer_flush(void);
static void defer_note_trigger(void *caller);

void psp_gx_flush_batch(void) {
    defer_note_trigger(__builtin_return_address(0));
    defer_flush();
    psp_gx_flush_batch_only();
}

void psp_gx_flush_batch_only(void) {
    if (!batch.valid) {
        return;
    }
    batch.valid = 0;
    sceKernelDcacheWritebackRange(batch.start, (u32)batch.count * sizeof(GeVertex));
    sceGuDrawArray(batch.ge_prim, GE_VERTEX_TYPE, batch.count, NULL, batch.start);
    frame_draws++;
}

void psp_gx_draw_stats(u32 *draws, u32 *prims) {
    *draws = frame_draws;
    *prims = frame_prims;
    frame_draws = frame_prims = 0;
}

/* ---------------------------------------------------------------------------
 * The 640x480 layout on the 16:9 screen
 *
 * The 2D layout keeps its proportions in the middle of the screen (the 3D
 * projection is psp_projection_widen wider than 4:3, and the screen-space
 * matrix maps the layout by the 4:3 aspect). Each UI object (TObject's
 * render walk: psp_ui_anchor_push/pop) moves to the screen's side its first
 * screen-space primitive is on, by the extra width; its children move with
 * it. A primitive across the whole layout (a fade, a backdrop) stretches
 * over the whole screen.
 * ------------------------------------------------------------------------- */

#define UI_CENTRE_ZONE 100.0f /* layout pixels either side of the centre that stay put */
#define UI_ANCHOR_DEPTH 32

static int ui_anchor_depth;
static int ui_anchor_enabled; /* TMainTask::render_ui's trees only */
static struct {
    s8 decided;
    s8 inherited; /* children take the decision too (not for a backdrop's) */
    f32 offset;
    const void *owner;
} ui_anchor[UI_ANCHOR_DEPTH];

/* The shift each object last drew with (psp_ui_anchor_of): effects spawned
 * at an object's layout position move with it. */
#define UI_ANCHOR_MEMORY 32
static struct {
    const void *owner;
    f32 offset;
} ui_anchor_memory[UI_ANCHOR_MEMORY];
static int ui_anchor_memory_next;

static void remember_anchor(const void *owner, f32 offset) {
    int i;
    if (owner == NULL) {
        return;
    }
    for (i = 0; i < UI_ANCHOR_MEMORY; i++) {
        if (ui_anchor_memory[i].owner == owner) {
            ui_anchor_memory[i].offset = offset;
            return;
        }
    }
    ui_anchor_memory[ui_anchor_memory_next].owner = owner;
    ui_anchor_memory[ui_anchor_memory_next].offset = offset;
    ui_anchor_memory_next = (ui_anchor_memory_next + 1) % UI_ANCHOR_MEMORY;
}

float psp_ui_anchor_of(const void *object) {
    int i;
    for (i = 0; i < UI_ANCHOR_MEMORY; i++) {
        if (ui_anchor_memory[i].owner == object) {
            return ui_anchor_memory[i].offset;
        }
    }
    return 0.0f;
}

static void decide_anchor(f32 offset) {
    ui_anchor[ui_anchor_depth - 1].decided = 1;
    ui_anchor[ui_anchor_depth - 1].inherited = 1;
    ui_anchor[ui_anchor_depth - 1].offset = offset;
    remember_anchor(ui_anchor[ui_anchor_depth - 1].owner, offset);
}

/* The layout pixels the screen has beyond 640 on each side. */
static f32 ui_extra(void) {
    return 0.5f * 640.0f * ((480.0f / 272.0f) / (640.0f / 480.0f) - 1.0f);
}

/* The side a layout span x0..x1 is on: its shift. */
static f32 anchor_for_span(f32 lo, f32 hi) {
    f32 centre = 0.5f * (lo + hi);
    return centre < 320.0f - UI_CENTRE_ZONE ? -ui_extra() : centre > 320.0f + UI_CENTRE_ZONE ? ui_extra() : 0.0f;
}

void psp_ui_anchor_place(float x0, float x1) {
    if (ui_anchor_enabled && ui_anchor_depth > 0 && ui_anchor_depth <= UI_ANCHOR_DEPTH &&
        !ui_anchor[ui_anchor_depth - 1].decided) {
        decide_anchor(anchor_for_span(x0, x1));
    }
}

void psp_ui_anchor_fix(float offset) {
    if (ui_anchor_enabled && ui_anchor_depth > 0 && ui_anchor_depth <= UI_ANCHOR_DEPTH) {
        decide_anchor(offset);
    }
}

void psp_ui_anchor_enable(int on) {
    ui_anchor_enabled = on;
}


void psp_ui_anchor_push(const void *owner) {
    if (ui_anchor_depth < UI_ANCHOR_DEPTH) {
        if (ui_anchor_depth > 0 && ui_anchor[ui_anchor_depth - 1].decided && ui_anchor[ui_anchor_depth - 1].inherited) {
            ui_anchor[ui_anchor_depth] = ui_anchor[ui_anchor_depth - 1];
            ui_anchor[ui_anchor_depth].owner = owner;
            if (ui_anchor_enabled) {
                remember_anchor(owner, ui_anchor[ui_anchor_depth].offset);
            }
        } else {
            ui_anchor[ui_anchor_depth].decided = 0;
            ui_anchor[ui_anchor_depth].inherited = 0;
            ui_anchor[ui_anchor_depth].offset = 0.0f;
            ui_anchor[ui_anchor_depth].owner = owner;
        }
    }
    ui_anchor_depth++;
}

void psp_ui_anchor_pop(void) {
    if (ui_anchor_depth > 0) {
        ui_anchor_depth--;
    }
}

static int ui_anchor_saved_enabled;

void psp_ui_anchor_begin_fixed(float offset) {
    ui_anchor_saved_enabled = ui_anchor_enabled;
    ui_anchor_enabled = 1;
    psp_ui_anchor_push(NULL);
    psp_ui_anchor_fix(offset);
}

void psp_ui_anchor_end_fixed(void) {
    psp_ui_anchor_pop();
    ui_anchor_enabled = ui_anchor_saved_enabled;
}

int psp_ui_anchor_active(void) {
    return ui_anchor_enabled && ui_anchor_depth > 0;
}

/* The current UI object's horizontal shift in layout pixels (0 outside UI
 * objects or before one has drawn). */
f32 psp_ui_anchor_offset(void) {
    if (!ui_anchor_enabled || ui_anchor_depth <= 0 || ui_anchor_depth > UI_ANCHOR_DEPTH || !ui_anchor[ui_anchor_depth - 1].decided) {
        return 0.0f;
    }
    return ui_anchor[ui_anchor_depth - 1].offset;
}

static void anchor_screen_primitive(void) {
    f32 lo = 1e30f, hi = -1e30f, offset;
    int i;
    GeVertex *v = prim.out;
    for (i = 0; i < prim.out_count; i++) {
        f32 x;
        if (v[i].z == 0.0f) {
            return;
        }
        x = v[i].x / v[i].z;
        lo = x < lo ? x : lo;
        hi = x > hi ? x : hi;
    }
    if (lo <= 1.0f && hi >= 639.0f) {
        f32 stretch = (480.0f / 272.0f) / (640.0f / 480.0f);
        for (i = 0; i < prim.out_count; i++) {
            v[i].x = (320.0f + (v[i].x / v[i].z - 320.0f) * stretch) * v[i].z;
        }
        /* An object with a backdrop across the screen keeps the rest of
         * its own drawing centred; its children (the windows over a death
         * screen's tint) still go to their sides. */
        if (ui_anchor_enabled && ui_anchor_depth > 0 && ui_anchor_depth <= UI_ANCHOR_DEPTH &&
            !ui_anchor[ui_anchor_depth - 1].decided) {
            decide_anchor(0.0f);
            ui_anchor[ui_anchor_depth - 1].inherited = 0;
        }
        return;
    }
    if (!ui_anchor_enabled || ui_anchor_depth <= 0 || ui_anchor_depth > UI_ANCHOR_DEPTH) {
        return;
    }
    if (!ui_anchor[ui_anchor_depth - 1].decided) {
        decide_anchor(anchor_for_span(lo, hi));
    }
    offset = ui_anchor[ui_anchor_depth - 1].offset;
    if (offset != 0.0f) {
        for (i = 0; i < prim.out_count; i++) {
            v[i].x += offset * v[i].z;
        }
    }
}

static void draw_collected(void) {
    DrawKey key;
    int ge_prim, has_normals = vcd[GX_VA_NRM] != GX_NONE;
    if (prim.out == NULL || prim.out_count == 0) {
        return;
    }
    defer_flush(); /* the deferred model draws go first, in their order */
    if (pos_screen_space[current_mtx] && !prim.matrix_per_vertex) {
        anchor_screen_primitive();
    }
    psp_gx_use_projection(!pos_screen_space[current_mtx]);
    ge_list_state_valid = 0; /* this draw sets up the GE state its own way */
    frame_prims++;
    ge_prim = ge_primitive(prim.prim);
    if (prim.matrix_per_vertex || !(ge_prim == GU_TRIANGLES || ge_prim == GU_LINES || ge_prim == GU_POINTS)) {
        /* Strips and fans cannot be joined; per-vertex matrices draw with
         * an identity model matrix. */
        psp_gx_flush_batch();
        sceKernelDcacheWritebackRange(prim.out, (u32)prim.out_count * sizeof(GeVertex));
        restore_cpu_state();
        apply_state(has_normals);
        if (prim.matrix_per_vertex) {
            sceGuSetMatrix(GU_MODEL, &identity);
            forget_model();
        }
        sceGuDrawArray(ge_prim, GE_VERTEX_TYPE, prim.out_count, NULL, prim.out);
        frame_draws++;
        if (prim.matrix_per_vertex) {
            GXSetCurrentMtx((u32)current_mtx * 3);
        }
        return;
    }
    draw_key(&key, has_normals);
    if (batch.valid && batch.ge_prim == ge_prim && prim.out == batch.start + batch.count &&
        !ge_texture_state_dirty && !ge_material_state_dirty && memcmp(&key, &batch.key, sizeof(key)) == 0) {
        batch.count += prim.out_count;
        return;
    }
    psp_gx_flush_batch();
    restore_cpu_state();
    apply_state(has_normals);
    batch.valid = 1;
    batch.ge_prim = ge_prim;
    batch.start = prim.out;
    batch.count = prim.out_count;
    batch.key = key;
}

static void emit(const GeVertex *v) {
    if (prim.out_count < prim.out_capacity) {
        prim.out[prim.out_count++] = *v;
    }
}

static void vertex_done(void) {
    GeVertex v;
    const DecodePlan *pl = &plans[prim.fmt];
    if (pl->fast && fast_texgen()) {
        decode_fast(prim.pending, pl, &v);
    } else {
        decode_vertex(prim.pending, prim.fmt, &v);
    }
    if (prim.prim == GX_QUADS || prim.prim == 0x88) {
        prim.quad[prim.quad_len++] = v;
        if (prim.quad_len == 4) {
            emit(&prim.quad[0]);
            emit(&prim.quad[1]);
            emit(&prim.quad[2]);
            emit(&prim.quad[0]);
            emit(&prim.quad[2]);
            emit(&prim.quad[3]);
            prim.quad_len = 0;
        }
    } else {
        emit(&v);
    }
    if (--prim.remaining == 0) {
        draw_collected();
        prim.active = 0;
    }
}

PspGxCursor psp_gx_cursor;

/* Points GXVert.h's inline writes at the rest of the vertex being collected. */
static void sync_cursor(void) {
    if (prim.active) {
        psp_gx_cursor.cur = prim.pending + prim.pending_len;
        psp_gx_cursor.end = prim.pending + prim.vertex_bytes;
    } else {
        psp_gx_cursor.cur = psp_gx_cursor.end = NULL;
    }
}

void GXBegin(GXPrimitive type, GXVtxFmt vtxfmt, u16 nverts) {
    int capacity;
    prim.active = 0;
    prim.pending_len = 0;
    sync_cursor();
    if (nverts == 0 || (u32)vtxfmt >= NUM_FORMATS) {
        return;
    }
    prim.prim = (u8)type;
    prim.fmt = (u8)vtxfmt;
    prim.remaining = prim.total = nverts;
    prim.vertex_bytes = get_plan(vtxfmt)->bytes;
    prim.pending_len = 0;
    prim.quad_len = 0;
    prim.matrix_per_vertex = 0;
    if (prim.vertex_bytes == 0 || prim.vertex_bytes > MAX_VERTEX_BYTES) {
        return;
    }
    capacity = (type == GX_QUADS || type == 0x88) ? nverts / 4 * 6 : nverts;
    prim.out = (GeVertex *)psp_gx_vertex_memory((u32)capacity * sizeof(GeVertex));
    prim.out_capacity = prim.out != NULL ? capacity : 0;
    prim.out_count = 0;
    prim.active = 1;
    sync_cursor();
}

/* ---------------------------------------------------------------------------
 * The collector (GXVert.h)
 * ------------------------------------------------------------------------- */

/* Called once a write has filled the vertex: decodes it, and keeps any
 * bytes of the write that belong to the next one. */
static void vertex_filled(void) {
    while (prim.active && prim.pending_len >= prim.vertex_bytes) {
        u32 extra = prim.pending_len - prim.vertex_bytes;
        vertex_done();
        if (extra != 0) {
            memmove(prim.pending, prim.pending + prim.vertex_bytes, extra);
        }
        prim.pending_len = extra;
    }
    if (!prim.active) {
        prim.pending_len = 0;
    }
    sync_cursor();
}

/* The writes GXVert.h does not finish inline: n big-endian bytes of v. */
static void put_slow(u32 v, int n) {
    u8 *p;
    if (!prim.active) {
        return;
    }
    prim.pending_len = (u32)(psp_gx_cursor.cur - prim.pending);
    p = prim.pending + prim.pending_len;
    switch (n) {
    case 4:
        *p++ = (u8)(v >> 24);
        *p++ = (u8)(v >> 16);
        /* fall through */
    case 2:
        *p++ = (u8)(v >> 8);
        /* fall through */
    default:
        *p = (u8)v;
    }
    prim.pending_len += (u32)n;
    if (prim.pending_len >= prim.vertex_bytes) {
        vertex_filled();
    } else {
        sync_cursor();
    }
}

void psp_gx_put8_slow(u8 v) {
    put_slow(v, 1);
}

void psp_gx_put16_slow(u16 v) {
    put_slow(v, 2);
}

void psp_gx_put32_slow(u32 v) {
    put_slow(v, 4);
}

/* Whole vertices of a display list, straight from its bytes. */
static void put_vertices(const u8 *p, u32 count) {
    while (count-- != 0 && prim.active) {
        memcpy(prim.pending, p, prim.vertex_bytes);
        p += prim.vertex_bytes;
        prim.pending_len = prim.vertex_bytes;
        vertex_filled();
    }
}

/* The object code writing GXWGFifo directly assigns to (GXVert.h); its
 * operators never touch its bytes. */
unsigned char GXWGFifo[32];

/* ---------------------------------------------------------------------------
 * Display lists: GX's command stream, big-endian
 * ------------------------------------------------------------------------- */

/* A converted model's display list (psp_resources/formats/ginja.py). */
typedef struct {
    u32 magic;       /* "PGEL" */
    u32 list_offset; /* the GE commands, from the block */
    u32 size;        /* the whole block */
    u16 flags;
    u8 uv_frac;      /* fraction bits of 16-bit texture coordinates */
    u8 flushed;      /* written back from the data cache */
    s32 scroll_pair; /* the model's texture scroll s16 pair, from the block; 0: none */
    s32 uv_ref;      /* skinned: the first vertex's coordinates in the polygon list, from the block */
    s16 uv_orig[2];  /* ... as converted: the game scrolls them by adding to the list */
    u32 reserved;
    u8 bone_count;   /* skinned: the bones (vertex cache slots) of the weights */
    u8 bone_slots[8];
} PspGeList;

#define PSP_GE_LIST_MAGIC 0x4C454750u /* "PGEL" */
#define GE_LIST_NORMAL 1
#define GE_LIST_COLOR 2
#define GE_LIST_TEXTURE 4
#define GE_LIST_TEXTURE_FLOAT 8
#define GE_LIST_SKINNED 16

/* The material: the vertex colour, or channel 0's material colour (white
 * without colour channels). The GE's unlit colour is the vertex colour
 * whenever there is one, so a register colour over vertex colours goes
 * through lighting with no lights and a white ambient. */
/* Returns whether it changed the lighting (apply_state's record of it is
 * then stale). */
static int ge_list_material(int has_color, int lit) {
    u32 color;
    if (has_color && psp_gx_channel.mat_from_vertex && psp_gx_channel.num_chans > 0) {
        return 0;
    }
    color = psp_gx_channel.num_chans > 0 ? psp_gx_color(psp_gx_channel.mat_color) : 0xFFFFFFFFu;
    send_color_material(0);
    send_material(color);
    ge_material_state_dirty = 1;
    if (has_color && !lit) {
        int i;
        sceGuEnable(GU_LIGHTING);
        for (i = 0; i < 4; i++) {
            sceGuDisable(GU_LIGHT0 + i);
        }
        psp_gx_send_ambient(0xFFFFFFFFu);
        return 1;
    }
    return 0;
}

/* Texture coordinate generation 0 on the GE. 16-bit coordinates reach it
 * as value / 32768 and GX's as value / 2^frac; the scroll pair is in GX's
 * units. */
static void ge_list_texture(const PspGeList *h) {
    const TexGen *g = &texgens[0];
    const s16 *pair = h->scroll_pair != 0 ? (const s16 *)((const u8 *)h + h->scroll_pair) : NULL;
    f32 unit = 1.0f / (f32)(1 << h->uv_frac);
    f32 scale = (h->flags & GE_LIST_TEXTURE_FLOAT) ? 1.0f : 32768.0f * unit;
    f32 off_u = pair != NULL ? pair[0] * unit : 0.0f, off_v = pair != NULL ? pair[1] * unit : 0.0f;
    if ((h->flags & GE_LIST_SKINNED) && h->uv_ref != 0) {
        /* A skinned block's coordinates are scrolled where the game scrolls
         * them, in the polygon list: the offset is how far they moved. */
        const s16 *uv = (const s16 *)((const u8 *)h + h->uv_ref);
        off_u = (s16)(uv[0] - h->uv_orig[0]) * unit;
        off_v = (s16)(uv[1] - h->uv_orig[1]) * unit;
    }
    int has_matrix = num_texgens > 0 && g->mtx >= GX_TEXMTX0 && g->mtx < GX_IDENTITY;
    ScePspFMatrix4 t;
    f32(*m)[4];
    int r, rows;

    ge_texture_state_dirty = 1;
    if (num_texgens == 0 || (g->src == GX_TG_TEX0 && !has_matrix) ||
        (g->src != GX_TG_TEX0 && g->src != GX_TG_NRM && g->src != GX_TG_POS) || (!has_matrix && g->src != GX_TG_TEX0)) {
        send_tex_coords(scale, scale, off_u, off_v);
        return;
    }
    m = tex_mtx[(g->mtx - GX_TEXMTX0) / 3];
    rows = g->func == GX_TG_MTX3x4 && tex_mtx_rows[(g->mtx - GX_TEXMTX0) / 3] == 3 ? 3 : 2;
    for (r = 0; r < 3; r++) {
        f32 x, y, z, w;
        if (r >= rows) {
            x = y = z = 0.0f, w = 1.0f;
        } else if (g->src == GX_TG_TEX0) {
            /* GX's input is (s, t, 1, 1) with s = scale u + off_u */
            x = m[r][0] * scale, y = m[r][1] * scale, z = 0.0f;
            w = m[r][0] * off_u + m[r][1] * off_v + m[r][2] + m[r][3];
        } else {
            x = m[r][0], y = m[r][1], z = m[r][2], w = m[r][3];
        }
        (&t.x.x)[r] = x;
        (&t.y.x)[r] = y;
        (&t.z.x)[r] = z;
        (&t.w.x)[r] = w;
    }
    t.x.w = t.y.w = t.z.w = 0.0f;
    t.w.w = 1.0f;
    sceGuSetMatrix(GU_TEXTURE, &t);
    sceGuTexMapMode(GU_TEXTURE_MATRIX, 0, 0);
    ge_sent_check();
    ge_sent.map_known = 1;
    ge_sent.map_coords = 0;
    sceGuTexProjMapMode(g->src == GX_TG_TEX0 ? GU_UV : g->src == GX_TG_NRM ? GU_NORMAL : GU_POSITION);
}

static int defer_record(PspGeList *h);

static void call_ge_list(PspGeList *h) {
    int state, lighting_changed;
    if (defer_active && !defer_bypass && !defer_replaying && defer_record(h)) {
        return;
    }
    PSP_PROF_PUSH_FINE("gx: GE list call");
    psp_gx_flush_batch();
    psp_gx_use_projection(1);
    if (!h->flushed) {
        h->flushed = 1;
        sceKernelDcacheWritebackRange(h, h->size);
    }
    psp_gx_reserve_list();
    {
        /* The state the previous list set up stands while no GX call
         * changed what it reads and no other draw changed the GE's. */
        static u32 last_gen, last_epoch, last_flags;
        static int last_state;
        u32 flags = h->flags & (GE_LIST_NORMAL | GE_LIST_COLOR);
        if (ge_list_state_valid && last_gen == psp_gx_state_gen && last_epoch == psp_gx_state_epoch &&
            last_flags == flags) {
            state = last_state;
            lighting_changed = 0;
        } else {
            restore_cpu_state();
            state = apply_state(h->flags & GE_LIST_NORMAL);
            lighting_changed = ge_list_material(h->flags & GE_LIST_COLOR, state & 2);
            last_gen = psp_gx_state_gen;
            last_epoch = psp_gx_state_epoch;
            last_flags = flags;
            last_state = state;
            ge_list_state_valid = 1;
        }
    }
    if ((state & 1) && (h->flags & GE_LIST_TEXTURE)) {
        ge_list_texture(h);
    }
    if (psp_gx_experiment != 2) {
        sceGuCallList((const u8 *)h + h->list_offset);
    }
    /* The blocks hold no state of their own: only ge_list_material's
     * lighting change makes apply_state's record stale. */
    if (lighting_changed) {
        sent.lit = sent.light_mask = -1;
    }
    PSP_PROF_POP_FINE();
}

/* A skinned block (psp_chunk_skin.h): bones[i] is the 3x4 matrix of the
 * block's bone i. The model matrix is the identity the chunk drawing loads. */
void psp_gx_call_ge_list_skinned(void *block, const f32 (*const *bones)[4]) {
    PspGeList *h = (PspGeList *)block;
    int i;
    psp_gx_flush_batch();
    defer_bypass = 1; /* its bones go to the GE now: not deferred */
    psp_gx_reserve_list(); /* the bones and the draw in the same list */
    for (i = 0; i < h->bone_count && i < 8; i++) {
        const f32(*m)[4] = bones[i];
        ScePspFMatrix4 b;
        b.x.x = m[0][0], b.x.y = m[1][0], b.x.z = m[2][0], b.x.w = 0;
        b.y.x = m[0][1], b.y.y = m[1][1], b.y.z = m[2][1], b.y.w = 0;
        b.z.x = m[0][2], b.z.y = m[1][2], b.z.z = m[2][2], b.z.w = 0;
        b.w.x = m[0][3], b.w.y = m[1][3], b.w.z = m[2][3], b.w.w = 1;
        sceGuBoneMatrix((unsigned)i, &b);
    }
    call_ge_list(h);
    defer_bypass = 0;
}

void GXCallDisplayList(void *list, u32 nbytes) {
    const u8 *p = (const u8 *)list, *end = p + nbytes;
    static int reported;
    if (((uaddr)list & 3) == 0 && nbytes >= sizeof(PspGeList) && ((PspGeList *)list)->magic == PSP_GE_LIST_MAGIC) {
        call_ge_list((PspGeList *)list);
        return;
    }
    while (p < end) {
        u8 op = *p++;
        if (op >= 0x80 && op < 0xC0) {
            u16 count;
            u32 bytes;
            if (p + 2 > end) {
                break;
            }
            count = be16(p);
            p += 2;
            GXBegin((GXPrimitive)(op & 0xF8), (GXVtxFmt)(op & 7), count);
            bytes = (u32)count * get_plan(op & 7)->bytes;
            if (p + bytes > end) {
                break;
            }
            put_vertices(p, count);
            p += bytes;
            continue;
        }
        switch (op) {
        case 0x00: /* NOP */
        case 0x48: /* invalidate vertex cache */
            break;
        case 0x08: /* CP register: register byte, value */
            p += 5;
            break;
        case 0x10: { /* XF registers: count - 1, address, values */
            u16 n = p + 2 <= end ? be16(p) : 0;
            p += 4 + 4 * ((u32)n + 1);
            break;
        }
        case 0x20:
        case 0x28:
        case 0x30:
        case 0x38: /* indexed XF loads */
            p += 4;
            break;
        case 0x61: /* BP register */
            p += 4;
            break;
        default:
            if (!reported) {
                OSReport("GXCallDisplayList: unknown command 0x%02x\n", op);
                reported = 1;
            }
            return;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Matrices
 * ------------------------------------------------------------------------- */

/* The model matrix the GE has, so an unchanged one is not sent again. */
static f32 sent_model[3][4];
static int sent_model_valid;
static u32 sent_model_epoch;

static void forget_model(void) {
    sent_model_valid = 0;
}

static void load_model(f32 m[3][4]) {
    ScePspFMatrix4 ge;
    if (sent_model_valid && sent_model_epoch == psp_gx_state_epoch && memcmp(sent_model, m, sizeof(sent_model)) == 0) {
        return;
    }
    psp_gx_flush_batch_only();
    memcpy(sent_model, m, sizeof(sent_model));
    sent_model_valid = 1;
    sent_model_epoch = psp_gx_state_epoch;
    ge.x.x = m[0][0], ge.x.y = m[1][0], ge.x.z = m[2][0], ge.x.w = 0;
    ge.y.x = m[0][1], ge.y.y = m[1][1], ge.y.z = m[2][1], ge.y.w = 0;
    ge.z.x = m[0][2], ge.z.y = m[1][2], ge.z.z = m[2][2], ge.z.w = 0;
    ge.w.x = m[0][3], ge.w.y = m[1][3], ge.w.z = m[2][3], ge.w.w = 1;
    sceGuSetMatrix(GU_MODEL, &ge);
}

void psp_gx_mark_screen_space(void) {
    pos_screen_space[current_mtx] = 1;
}

void GXLoadPosMtxImm(f32 mtx[3][4], u32 id) {
    int i = (int)(id / 3);
    if (i < 0 || i >= 10) {
        return;
    }
    pos_screen_space[i] = 0;
    memcpy(pos_mtx[i], mtx, sizeof(pos_mtx[i]));
    if (i == current_mtx) {
        load_model(pos_mtx[i]);
    }
}

void GXLoadNrmMtxImm(f32 mtx[3][4], u32 id) {
    int i = (int)(id / 3);
    if (i >= 0 && i < 10) {
        memcpy(nrm_mtx[i], mtx, sizeof(nrm_mtx[i]));
    }
}

void GXLoadTexMtxImm(f32 mtx[][4], u32 id, GXTexMtxType type) {
    int i = (int)((id - GX_TEXMTX0) / 3);
    int rows = type == GX_MTX2x4 ? 2 : 3;
    if (id < GX_TEXMTX0 || i >= 10) {
        return;
    }
    memset(tex_mtx[i], 0, sizeof(tex_mtx[i]));
    memcpy(tex_mtx[i], mtx, (size_t)rows * sizeof(mtx[0]));
    tex_mtx_rows[i] = (u8)rows;
}

void GXSetCurrentMtx(u32 id) {
    int i = (int)(id / 3);
    if (i < 0 || i >= 10) {
        return;
    }
    current_mtx = i;
    load_model(pos_mtx[i]);
}

/* ---------------------------------------------------------------------------
 * Texture coordinates and the TEV
 * ------------------------------------------------------------------------- */

void GXSetNumTexGens(u8 nTexGens) {
    num_texgens = nTexGens;
}

void GXSetTexCoordGen2(GXTexCoordID dst_coord, GXTexGenType func, GXTexGenSrc src_param, u32 mtx, GXBool normalize,
                       u32 postmtx) {
    (void)normalize;
    (void)postmtx;
    if ((u32)dst_coord < MAX_TEXGENS) {
        texgens[dst_coord].func = (u8)func;
        texgens[dst_coord].src = (u8)src_param;
        texgens[dst_coord].mtx = (u8)mtx;
    }
}

void GXSetNumTevStages(u8 nStages) {
    num_stages = nStages;
}

void GXSetTevOrder(GXTevStageID stage, GXTexCoordID coord, GXTexMapID map, GXChannelID color) {
    if ((u32)stage < MAX_STAGES) {
        stages[stage].coord = (u8)coord;
        stages[stage].map = (u8)map;
        stages[stage].color = (u8)color;
        psp_gx_state_gen++;
    }
}

void GXSetTevOp(GXTevStageID id, GXTevMode mode) {
    if ((u32)id < MAX_STAGES) {
        stages[id].mode = (u8)mode;
        psp_gx_state_gen++;
    }
}

void GXSetTevColorIn(GXTevStageID stage, GXTevColorArg a, GXTevColorArg b, GXTevColorArg c, GXTevColorArg d) {
    if ((u32)stage < MAX_STAGES) {
        psp_gx_state_gen++;
        stages[stage].mode = 0xFF;
        stages[stage].in[0] = (u8)a;
        stages[stage].in[1] = (u8)b;
        stages[stage].in[2] = (u8)c;
        stages[stage].in[3] = (u8)d;
    }
}

void GXSetTevColorOp(GXTevStageID stage, GXTevOp op, GXTevBias bias, GXTevScale scale, GXBool clamp,
                     GXTevRegID out_reg) {
    (void)stage;
    (void)op;
    (void)bias;
    (void)scale;
    (void)clamp;
    (void)out_reg;
}

/* Indirect texturing, swap tables and the like have no GE counterpart. */
void GXSetTevDirect(GXTevStageID tev_stage) {
    (void)tev_stage;
}

void GXSetTevIndWarp(GXTevStageID tev_stage, GXIndTexStageID ind_stage, GXBool signed_offsets, GXBool replace_mode,
                     GXIndTexMtxID matrix_sel) {
    (void)tev_stage;
    (void)ind_stage;
    (void)signed_offsets;
    (void)replace_mode;
    (void)matrix_sel;
}

void GXSetTevSwapMode(GXTevStageID stage, GXTevSwapSel ras_sel, GXTevSwapSel tex_sel) {
    (void)stage;
    (void)ras_sel;
    (void)tex_sel;
}

void GXSetTevSwapModeTable(GXTevSwapSel table, GXTevColorChan red, GXTevColorChan green, GXTevColorChan blue,
                           GXTevColorChan alpha) {
    (void)table;
    (void)red;
    (void)green;
    (void)blue;
    (void)alpha;
}

void GXSetNumIndStages(u8 nIndStages) {
    (void)nIndStages;
}

void GXSetIndTexOrder(GXIndTexStageID ind_stage, GXTexCoordID tex_coord, GXTexMapID tex_map) {
    (void)ind_stage;
    (void)tex_coord;
    (void)tex_map;
}

void GXSetIndTexCoordScale(GXIndTexStageID ind_state, GXIndTexScale scale_s, GXIndTexScale scale_t) {
    (void)ind_state;
    (void)scale_s;
    (void)scale_t;
}

void GXSetIndTexMtx(GXIndTexMtxID mtx_sel, f32 offset[2][3], s8 scale_exp) {
    (void)mtx_sel;
    (void)offset;
    (void)scale_exp;
}

/* ---------------------------------------------------------------------------
 * Pixel state
 * ------------------------------------------------------------------------- */

static int ge_compare(GXCompare c) {
    static const int map[8] = {GU_NEVER, GU_LESS, GU_EQUAL, GU_LEQUAL, GU_GREATER, GU_NOTEQUAL, GU_GEQUAL, GU_ALWAYS};
    return map[c & 7];
}

void GXSetZMode(GXBool compare_enable, GXCompare func, GXBool update_enable) {
    static u32 last = 0xFFFFFFFF, last_epoch;
    u32 key = (u32)compare_enable | (u32)func << 8 | (u32)update_enable << 16;
    cur_z[0] = compare_enable, cur_z[1] = func, cur_z[2] = update_enable;
    if (key == last && last_epoch == psp_gx_state_epoch) {
        return;
    }
    last = key;
    last_epoch = psp_gx_state_epoch;
    psp_gx_flush_batch_only();
    if (compare_enable) {
        sceGuEnable(GU_DEPTH_TEST);
        sceGuDepthFunc(ge_compare(func));
    } else {
        sceGuDisable(GU_DEPTH_TEST);
    }
    sceGuDepthMask(update_enable ? 0 : 1);
}

void GXSetZCompLoc(GXBool before_tex) {
    (void)before_tex;
}

void GXSetColorUpdate(GXBool update_enable) {
    static int last = -1;
    static u32 last_epoch;
    if (last == (int)update_enable && last_epoch == psp_gx_state_epoch) {
        return;
    }
    last = (int)update_enable;
    last_epoch = psp_gx_state_epoch;
    psp_gx_flush_batch();
    sceGuPixelMask(update_enable ? 0 : 0x00FFFFFF);
}

void GXSetAlphaCompare(GXCompare comp0, u8 ref0, GXAlphaOp op, GXCompare comp1, u8 ref1) {
    /* One comparison is what the GE has; GX's second is usually "always". */
    GXCompare comp = comp0;
    u8 ref = ref0;
    static u32 last = 0xFFFFFFFF, last_epoch;
    u32 key = (u32)comp0 | (u32)ref0 << 4 | (u32)op << 12 | (u32)comp1 << 16 | (u32)ref1 << 20;
    cur_alpha[0] = comp0, cur_alpha[1] = ref0, cur_alpha[2] = op, cur_alpha[3] = comp1, cur_alpha[4] = ref1;
    if (key == last && last_epoch == psp_gx_state_epoch) {
        return;
    }
    last = key;
    last_epoch = psp_gx_state_epoch;
    psp_gx_flush_batch_only();
    if (comp0 == GX_ALWAYS && op == GX_AOP_AND) {
        comp = comp1, ref = ref1;
    }
    if (comp == GX_ALWAYS) {
        sceGuDisable(GU_ALPHA_TEST);
        return;
    }
    sceGuAlphaFunc(ge_compare(comp), ref, 0xFF);
    sceGuEnable(GU_ALPHA_TEST);
}

/* GX blend factors as the GE's: zero and one are fixed colours. */
static void ge_factor(GXBlendFactor f, int source, int *factor, u32 *fix) {
    *fix = 0;
    switch (f) {
    case GX_BL_ZERO:
        *factor = GU_FIX;
        *fix = 0;
        break;
    case GX_BL_ONE:
        *factor = GU_FIX;
        *fix = 0xFFFFFF;
        break;
    case GX_BL_SRCCLR: /* GX_BL_DSTCLR as a source factor */
        *factor = source ? GU_DST_COLOR : GU_SRC_COLOR;
        break;
    case GX_BL_INVSRCCLR:
        *factor = source ? GU_ONE_MINUS_DST_COLOR : GU_ONE_MINUS_SRC_COLOR;
        break;
    case GX_BL_SRCALPHA:
        *factor = GU_SRC_ALPHA;
        break;
    case GX_BL_INVSRCALPHA:
        *factor = GU_ONE_MINUS_SRC_ALPHA;
        break;
    case GX_BL_DSTALPHA:
        /* The game's frame buffer (GX_PF_RGB8_Z24) has no alpha: GX reads
         * destination alpha as 1. Neither does the PSP's (5650), whose
         * destination alpha the GE would read as 0. */
        *factor = GU_FIX;
        *fix = 0xFFFFFF;
        break;
    default: /* GX_BL_INVDSTALPHA */
        *factor = GU_FIX;
        *fix = 0;
        break;
    }
}

void GXSetBlendMode(GXBlendMode type, GXBlendFactor src_factor, GXBlendFactor dst_factor, GXLogicOp op) {
    int src, dst;
    u32 src_fix, dst_fix;
    static u32 last = 0xFFFFFFFF, last_epoch;
    u32 key = (u32)type | (u32)src_factor << 8 | (u32)dst_factor << 16;
    cur_blend[0] = type, cur_blend[1] = src_factor, cur_blend[2] = dst_factor, cur_blend[3] = op;
    if (key == last && last_epoch == psp_gx_state_epoch) {
        return;
    }
    last = key;
    last_epoch = psp_gx_state_epoch;
    psp_gx_flush_batch_only();
    if (type == GX_BM_NONE || type == GX_BM_LOGIC) {
        sceGuDisable(GU_BLEND);
        return;
    }
    if (type == GX_BM_SUBTRACT) {
        sceGuBlendFunc(GU_REVERSE_SUBTRACT, GU_FIX, GU_FIX, 0xFFFFFF, 0xFFFFFF);
        sceGuEnable(GU_BLEND);
        return;
    }
    ge_factor(src_factor, 1, &src, &src_fix);
    ge_factor(dst_factor, 0, &dst, &dst_fix);
    sceGuBlendFunc(GU_ADD, src, dst, src_fix, dst_fix);
    sceGuEnable(GU_BLEND);
}

void GXSetLineWidth(u8 width, GXTexOffset texOffsets) {
    (void)width;
    (void)texOffsets;
}


void GXInitFogAdjTable(GXFogAdjTable *table, u16 width, f32 projmtx[4][4]) {
    (void)table;
    (void)width;
    (void)projmtx;
}

void GXSetFogRangeAdj(GXBool enable, u16 center, GXFogAdjTable *table) {
    (void)enable;
    (void)center;
    (void)table;
}

/* Copies of the frame into a texture (snapshots, screen effects) are not
 * made yet: the texture keeps what it holds. */
void GXSetTexCopySrc(u16 left, u16 top, u16 wd, u16 ht) {
    (void)left;
    (void)top;
    (void)wd;
    (void)ht;
}

void GXSetTexCopyDst(u16 wd, u16 ht, GXTexFmt fmt, GXBool mipmap) {
    (void)wd;
    (void)ht;
    (void)fmt;
    (void)mipmap;
}

void GXCopyTex(void *dest, GXBool clear) {
    (void)dest;
    (void)clear;
}

/* ---------------------------------------------------------------------------
 * Deferred model draws, sorted by texture
 *
 * The GameCube switches textures nearly for free, and the game's static
 * scene binds one per model list: some 660 binds a frame in Pioneer 2 for
 * 275 textures, each a texture cache flush and fresh texel reads on the GE.
 * Between psp_gx_defer_begin and psp_gx_defer_end (the scene's sections),
 * opaque converted-model draws are kept with the state they read instead
 * of drawn, then drawn sorted by texture: opaque surfaces with depth tests
 * come out the same in any order. Blended draws are drawn at once (after the
 * kept ones), as is anything else: a GX call sending state the kept draws do
 * not keep sends them first (psp_gx_flush_batch), so the order around it
 * holds. The GX state is the game's again afterwards.
 * ------------------------------------------------------------------------- */

#define DEFERRED_MAX 512
/* The kept draws go out every DEFER_CHUNK, sorted among themselves: the GE
 * keeps drawing while the CPU walks the scene (one batch at the scene's end
 * left it idle for 30 ms, then late). */
#define DEFER_CHUNK 96

typedef struct {
    PspGeList *h;
    u32 key; /* the texture's address: what the draws sort by */
    f32 mtx[3][4];
    u32 tex[8];
    TevStage st0;
    PspGxChannel channel;
    u8 num_texgens;
    TexGen texgen0;
    s8 texmtx_index;
    u8 texmtx_rows;
    f32 texmtx[3][4];
    u32 blend[4], alpha[5], z[3];
    int cull;
    PspGxFog fog;
} Deferred;

static Deferred deferred[DEFERRED_MAX];
static u16 deferred_order[DEFERRED_MAX];
static int deferred_count;

/* What sends the kept draws early (the frame report): flushes, the draws
 * they sent, and the callers of psp_gx_flush_batch that forced them. */
#define DEFER_TRIGGERS 8
static u32 defer_flushes, defer_drawn;
static struct {
    void *caller;
    u32 count;
} defer_triggers[DEFER_TRIGGERS];

static void defer_note_trigger(void *caller) {
    int i, least = 0;
    if (deferred_count == 0 || defer_replaying) {
        return;
    }
    for (i = 0; i < DEFER_TRIGGERS; i++) {
        if (defer_triggers[i].caller == caller) {
            defer_triggers[i].count++;
            return;
        }
        if (defer_triggers[i].count < defer_triggers[least].count) {
            least = i;
        }
    }
    defer_triggers[least].caller = caller;
    defer_triggers[least].count = 1;
}

void psp_gx_defer_report(u32 frames) {
    int i;
    if (defer_flushes == 0) {
        return;
    }
    OSReport("perf: deferred draws: %u sends, %u draws a frame (%u a send); early sends from:", defer_flushes / frames,
             defer_drawn / frames, defer_drawn / defer_flushes);
    for (i = 0; i < DEFER_TRIGGERS; i++) {
        if (defer_triggers[i].count != 0) {
            OSReport(" %p x%u", (void *)((uaddr)defer_triggers[i].caller - 0x08804000u), defer_triggers[i].count / frames);
        }
    }
    OSReport("\n");
    defer_flushes = defer_drawn = 0;
    memset(defer_triggers, 0, sizeof(defer_triggers));
}

static int defer_record(PspGeList *h) {
    Deferred *d;
    const TexGen *g = &texgens[0];
    if (cur_blend[0] != GX_BM_NONE || pos_screen_space[current_mtx] || psp_gx_experiment == 2) {
        return 0;
    }
    if (deferred_count >= DEFER_CHUNK) {
        defer_flush();
    }
    d = &deferred[deferred_count++];
    d->h = h;
    memcpy(d->mtx, pos_mtx[current_mtx], sizeof(d->mtx));
    d->st0 = stages[0];
    psp_gx_map_get(d->st0.map, d->tex);
    d->key = d->st0.map < 8 ? d->tex[0] : 0;
    d->channel = psp_gx_channel;
    d->num_texgens = num_texgens;
    d->texgen0 = *g;
    d->texmtx_index = -1;
    if (num_texgens > 0 && g->mtx >= GX_TEXMTX0 && g->mtx < GX_IDENTITY) {
        d->texmtx_index = (s8)((g->mtx - GX_TEXMTX0) / 3);
        d->texmtx_rows = tex_mtx_rows[d->texmtx_index];
        memcpy(d->texmtx, tex_mtx[d->texmtx_index], sizeof(d->texmtx));
    }
    memcpy(d->blend, cur_blend, sizeof(d->blend));
    memcpy(d->alpha, cur_alpha, sizeof(d->alpha));
    memcpy(d->z, cur_z, sizeof(d->z));
    d->cull = psp_gx_cull_mode;
    d->fog = psp_gx_fog;
    return 1;
}

/* Puts back the state a kept draw had; `prev`, the draw before it in this
 * send (or NULL), skips the settings that are the same. */
static void defer_apply(const Deferred *d, const Deferred *prev) {
    if (prev != NULL && memcmp(prev->blend, d->blend, sizeof(d->blend)) == 0 &&
        memcmp(prev->alpha, d->alpha, sizeof(d->alpha)) == 0 && memcmp(prev->z, d->z, sizeof(d->z)) == 0 &&
        prev->cull == d->cull && memcmp(&prev->fog, &d->fog, sizeof(d->fog)) == 0 &&
        memcmp(&prev->st0, &d->st0, sizeof(d->st0)) == 0 && memcmp(prev->tex, d->tex, sizeof(d->tex)) == 0 &&
        memcmp(&prev->channel, &d->channel, sizeof(d->channel)) == 0 && prev->num_texgens == d->num_texgens &&
        memcmp(&prev->texgen0, &d->texgen0, sizeof(d->texgen0)) == 0 && d->texmtx_index < 0 &&
        prev->texmtx_index < 0) {
        load_model((f32(*)[4])d->mtx);
        return;
    }
    if (memcmp(&stages[0], &d->st0, sizeof(d->st0)) != 0) {
        stages[0] = d->st0;
        psp_gx_state_gen++;
    }
    psp_gx_map_set(d->st0.map, d->tex);
    if (memcmp(&psp_gx_channel, &d->channel, sizeof(d->channel)) != 0) {
        psp_gx_channel = d->channel;
        psp_gx_state_gen++;
    }
    num_texgens = d->num_texgens;
    texgens[0] = d->texgen0;
    if (d->texmtx_index >= 0) {
        tex_mtx_rows[d->texmtx_index] = d->texmtx_rows;
        memcpy(tex_mtx[d->texmtx_index], d->texmtx, sizeof(d->texmtx));
    }
    GXSetBlendMode((GXBlendMode)d->blend[0], (GXBlendFactor)d->blend[1], (GXBlendFactor)d->blend[2],
                   (GXLogicOp)d->blend[3]);
    GXSetAlphaCompare((GXCompare)d->alpha[0], (u8)d->alpha[1], (GXAlphaOp)d->alpha[2], (GXCompare)d->alpha[3],
                      (u8)d->alpha[4]);
    GXSetZMode((GXBool)d->z[0], (GXCompare)d->z[1], (GXBool)d->z[2]);
    GXSetCullMode((GXCullMode)d->cull);
    GXSetFog((GXFogType)d->fog.type, d->fog.startz, d->fog.endz, d->fog.nearz, d->fog.farz, d->fog.color);
    load_model((f32(*)[4])d->mtx);
}

/* Draws the kept draws sorted by texture, then puts the GX state back. */
static void defer_flush(void) {
    static Deferred saved;
    static u32 saved_maps[8][8];
    static f32 saved_tex_mtx[10][3][4];
    static u8 saved_rows[10];
    int i, j, n = deferred_count;
    if (n == 0 || defer_replaying) {
        return;
    }
    defer_replaying = 1;
    defer_flushes++;
    defer_drawn += (u32)n;
    /* insertion sort by texture, stable: draws of one texture keep their order */
    for (i = 0; i < n; i++) {
        u16 k = (u16)i;
        for (j = i; j > 0 && deferred[deferred_order[j - 1]].key > deferred[k].key; j--) {
            deferred_order[j] = deferred_order[j - 1];
        }
        deferred_order[j] = k;
    }
    saved.st0 = stages[0];
    saved.channel = psp_gx_channel;
    saved.num_texgens = num_texgens;
    saved.texgen0 = texgens[0];
    memcpy(saved.blend, cur_blend, sizeof(saved.blend));
    memcpy(saved.alpha, cur_alpha, sizeof(saved.alpha));
    memcpy(saved.z, cur_z, sizeof(saved.z));
    saved.cull = psp_gx_cull_mode;
    saved.fog = psp_gx_fog;
    for (i = 0; i < 8; i++) {
        psp_gx_map_get(i, saved_maps[i]);
    }
    memcpy(saved_tex_mtx, tex_mtx, sizeof(saved_tex_mtx));
    memcpy(saved_rows, tex_mtx_rows, sizeof(saved_rows));

    for (i = 0; i < n; i++) {
        const Deferred *d = &deferred[deferred_order[i]];
        defer_apply(d, i > 0 ? &deferred[deferred_order[i - 1]] : NULL);
        call_ge_list(d->h);
    }
    deferred_count = 0;

    stages[0] = saved.st0;
    psp_gx_channel = saved.channel;
    num_texgens = saved.num_texgens;
    texgens[0] = saved.texgen0;
    for (i = 0; i < 8; i++) {
        psp_gx_map_set(i, saved_maps[i]);
    }
    memcpy(tex_mtx, saved_tex_mtx, sizeof(saved_tex_mtx));
    memcpy(tex_mtx_rows, saved_rows, sizeof(saved_rows));
    psp_gx_state_gen++;
    GXSetBlendMode((GXBlendMode)saved.blend[0], (GXBlendFactor)saved.blend[1], (GXBlendFactor)saved.blend[2],
                   (GXLogicOp)saved.blend[3]);
    GXSetAlphaCompare((GXCompare)saved.alpha[0], (u8)saved.alpha[1], (GXAlphaOp)saved.alpha[2],
                      (GXCompare)saved.alpha[3], (u8)saved.alpha[4]);
    GXSetZMode((GXBool)saved.z[0], (GXCompare)saved.z[1], (GXBool)saved.z[2]);
    GXSetCullMode((GXCullMode)saved.cull);
    GXSetFog((GXFogType)saved.fog.type, saved.fog.startz, saved.fog.endz, saved.fog.nearz, saved.fog.farz,
             saved.fog.color);
    load_model(pos_mtx[current_mtx]);
    defer_replaying = 0;
}

void psp_gx_defer_begin(void) {
    defer_flush();
    defer_active = psp_gx_experiment != 4;
}

void psp_gx_defer_end(void) {
    defer_flush();
    defer_active = 0;
}
