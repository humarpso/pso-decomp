#define PSO_SDK_COMPACT_MATH
#include <dolphin/gx.h>
#ifdef __PSP__
#include <stdio.h>
#endif
#undef PSO_SDK_COMPACT_MATH
#include "types.h"
#include <dolphin/os.h>
#include "pso/render/GinjaDrawUtil.h"
#include "pso/render/GinjaView.h"
#include "pso/render/RenderSbssGlobals.h"
#include "pso/math/AngleLookup.h"
#include "pso/math/BoxCollision.h"
#include "pso/system/NinjaTypes.h"

GXPosNrmMtx gx_pos_mtx_index_table[10] = {
    GX_PNMTX0, GX_PNMTX1, GX_PNMTX2, GX_PNMTX3, GX_PNMTX4, GX_PNMTX5, GX_PNMTX6, GX_PNMTX7, GX_PNMTX8, GX_PNMTX9,
};
GXTexMtx tex_matrix_id_table[10] = {
    GX_TEXMTX0, GX_TEXMTX1, GX_TEXMTX2, GX_TEXMTX3, GX_TEXMTX4, GX_TEXMTX5, GX_TEXMTX6, GX_TEXMTX7, GX_TEXMTX8, GX_TEXMTX9,
};
GXTexMapID list_texture_map_table[10] = {
    GX_TEXMAP0, GX_TEXMAP1, GX_TEXMAP2, GX_TEXMAP3, GX_TEXMAP4, GX_TEXMAP5, GX_TEXMAP6, GX_TEXMAP7, GX_TEXMAP_NULL,
};
GXTexObj list_texture_tex_obj;

extern "C" {
#pragma push
#pragma scheduling off
f32 xyz_distance(const Vec *a, const Vec *b) {
    f32 x = (a->z - b->z) * (a->z - b->z) + ((a->x - b->x) * (a->x - b->x) + (a->y - b->y) * (a->y - b->y));
    f32 r;
    if (x < 0.025f) {
        return 0.0f;
    }
    if (x > 0.0f) {
        volatile f32 y;
#ifdef __PSP__
        y = __builtin_sqrtf(x); // the FPU's sqrt.s; the Newton steps are software doubles here
#else
        f64 g = __frsqrte(x);
        g = 0.5 * g * (3.0 - g * g * x);
        g = 0.5 * g * (3.0 - g * g * x);
        g = 0.5 * g * (3.0 - g * g * x);
        y = (f32)(x * g);
#endif
        r = y;
    } else {
        r = x;
    }
    return r;
}
#pragma pop
}

void calc_box_bounds(Vec *corners, Vec *min, Vec *max) {
    s32 i;
    min->x = corners->x;
    min->y = corners->y;
    min->z = corners->z;
    max->x = corners->x;
    max->y = corners->y;
    max->z = corners->z;
    corners++;
    for (i = 1; i < 8; i++, corners++) {
        if (corners->x < min->x) min->x = corners->x;
        if (corners->y < min->y) min->y = corners->y;
        if (corners->z < min->z) min->z = corners->z;
        if (corners->x > max->x) max->x = corners->x;
        if (corners->y > max->y) max->y = corners->y;
        if (corners->z > max->z) max->z = corners->z;
    }
}

void calc_sphere_bounds(CollisionSphere *sphere, Vec *min, Vec *max) {
    min->x = sphere->center.x - sphere->radius;
    min->y = sphere->center.y - sphere->radius;
    min->z = sphere->center.z - sphere->radius;
    max->x = sphere->center.x + sphere->radius;
    max->y = sphere->center.y + sphere->radius;
    max->z = sphere->center.z + sphere->radius;
}

// {0.0f, 1.0f} pair in .sdata; the assembly below loads only the 1.0f. A lone 0.0f would go to .sbss,
// so the zero word before it is the pair's first element.
f32 translate_matrix_ps_constants[2] = {0.0f, 1.0f};

#ifdef __MWERKS__
asm void translate_current_matrix_ps(f32 x, f32 y, f32 z) {
#include "orig_asm/pso/render/GinjaDrawUtil/translate_current_matrix_ps.inc"
}
#else
void translate_current_matrix_ps(f32 x, f32 y, f32 z) {
    f32 (*m)[4] = *current_matrix;
    s32 i;
    for (i = 0; i < 3; i++) {
        m[i][3] += m[i][0] * x + m[i][1] * y + m[i][2] * z;
    }
}
#endif

#ifdef __MWERKS__
asm f32 lookup_sin_cos(s32 angle) {
#include "orig_asm/pso/render/GinjaDrawUtil/lookup_sin_cos.inc"
}
#else
f32 lookup_sin_cos(s32 angle) {
    // The assembly also returns the cosine in f2 for rotate_current_matrix_x_ps.
#ifdef __PSP__
    return psp_sin_lookup((u32)angle);
#else
    return sin_cos_table[(u32)angle & 0xFFFF].sin;
#endif
}
#endif

#ifdef __MWERKS__
asm void rotate_current_matrix_x_ps(s32 angle) {
#include "orig_asm/pso/render/GinjaDrawUtil/rotate_current_matrix_x_ps.inc"
}
#else
void rotate_current_matrix_x_ps(s32 angle) {
    f32 (*m)[4] = *current_matrix;
#ifdef __PSP__
    f32 s = psp_sin_lookup((u32)angle);
    f32 c = psp_cos_lookup((u32)angle);
#else
    f32 s = sin_cos_table[(u32)angle & 0xFFFF].sin;
    f32 c = sin_cos_table[(u32)angle & 0xFFFF].cos;
#endif
    s32 i;
    for (i = 0; i < 3; i++) {
        f32 y = m[i][1], z = m[i][2];
        m[i][1] = c * y + s * z;
        m[i][2] = c * z - s * y;
    }
}
#endif

#pragma push
#pragma scheduling off
void load_current_pos_matrix(s32 index) {
    GXLoadPosMtxImm(*current_matrix, gx_pos_mtx_index_table[index]);
}
#pragma pop

#pragma push
#pragma scheduling off
void load_current_tex_matrix(s32 index) {
    GXLoadTexMtxImm(*current_matrix, tex_matrix_id_table[index], GX_MTX3x4);
}
#pragma pop

#ifdef __PSP__
#define PSP_USER_RAM(p) ((u32)(p) - 0x08800000u < 0x01800000u)
#ifdef PSO_PSP_TRACE
extern "C" int psp_trace_callers(unsigned int *out, int n);
#endif
// A material asking for a texture its list does not hold, or a list whose
// entries are not textures (freed, never loaded): skip the bind and say so,
// where the GC would read whatever lies there and draw on.
static int psp_bad_list_texture(NJS_TEXLIST *list, s32 index) {
    GinjaTextureState *texture;
    const char *why = NULL;
    if (list == NULL || !PSP_USER_RAM(list) || !PSP_USER_RAM(list->textures)) {
        why = "no list";
    } else if ((u32)index >= list->nbTexture) {
        why = "index past the list";
    } else if (!PSP_USER_RAM(texture = list->textures[index].texture) || !PSP_USER_RAM(texture->surface) ||
               !PSP_USER_RAM(texture->surface->header.pixels)) {
        why = "entry not a loaded texture";
    }
    if (why == NULL) {
        return 0;
    }
#ifdef PSO_PSP_TRACE
    {
        static int reports;
        if (reports < 16) {
            unsigned int sites[10];
            int i, n = psp_trace_callers(sites, 10);
            reports++;
            printf("tex: %s: index %d of list %p (%d entries) from", why, (int)index, list,
                   (list != NULL && PSP_USER_RAM(list)) ? (int)list->nbTexture : -1);
            for (i = 0; i < n; i++) {
                printf(" 0x%08x", sites[i]);
            }
            printf("\n");
        }
    }
#endif
    return 1;
}
#endif

void load_list_texture(s32 index, s32 wrap_s, s32 wrap_t, s32 map) {
#ifdef __PSP__
    if (psp_bad_list_texture(current_render_context->textures, index)) {
        return;
    }
#endif
    GinjaTextureState *texture = current_render_context->textures->textures[index].texture;
    GinjaSurfaceState *surface = texture->surface;
    u32 flags = surface->header.flags;
    GXBool mipmap;
    if (flags & 0x80000000) {
        mipmap = GX_TRUE;
    } else {
        mipmap = GX_FALSE;
    }
    if (flags & 0x8000) {
        GXInitTexObjCI(&list_texture_tex_obj, surface->header.pixels, surface->header.width, surface->header.height,
                       (GXCITexFmt)surface->header.format, (GXTexWrapMode)wrap_s, (GXTexWrapMode)wrap_t, mipmap,
                       texture->tlut_name);
    } else {
        GXInitTexObj(&list_texture_tex_obj, surface->header.pixels, surface->header.width, surface->header.height,
                     (GXTexFmt)surface->header.format, (GXTexWrapMode)wrap_s, (GXTexWrapMode)wrap_t, mipmap);
    }
    GXLoadTexObj(&list_texture_tex_obj, list_texture_map_table[map]);
}

#ifdef __MWERKS__
asm void reorder_current_matrix_ps(void) {
#include "orig_asm/pso/render/GinjaDrawUtil/reorder_current_matrix_ps.inc"
}
#else
void reorder_current_matrix_ps(void) {
    // Rewrites the current 3x4 in place as its four columns (the paired layout the chunk transforms read).
    f32 (*m)[4] = *current_matrix;
    f32 t[12];
    s32 i;
    for (i = 0; i < 4; i++) {
        t[i * 3 + 0] = m[0][i];
        t[i * 3 + 1] = m[1][i];
        t[i * 3 + 2] = m[2][i];
    }
    memcpy(m, t, sizeof(t));
}
#endif

#ifdef __MWERKS__
asm void push_reordered_matrix_ps(void) {
#include "orig_asm/pso/render/GinjaDrawUtil/push_reordered_matrix_ps.inc"
}
#else
void push_reordered_matrix_ps(void) {
    // Pushes the current 3x4 rewritten as its four columns.
    f32 (*m)[4] = *current_matrix;
    f32 *dst = (f32 *)*(current_matrix + 1);
    s32 i;
    for (i = 0; i < 4; i++) {
        dst[i * 3 + 0] = m[0][i];
        dst[i * 3 + 1] = m[1][i];
        dst[i * 3 + 2] = m[2][i];
    }
    current_matrix++;
}
#endif
