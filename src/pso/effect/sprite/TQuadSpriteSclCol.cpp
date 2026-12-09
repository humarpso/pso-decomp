#include "types.h"
#include "pso/render/GinjaView.h"
#include "pso/effect/particle/ParticleDefinition.h"
#include "pso/effect/sprite/TQuadSpriteSclCol.h"
#include "pso/system/vector.h"
#include "pso/effect/sprite/TQuadSprite.h"
#include "pso/effect/particle/TParticleCtrl.h"
#include "pso/ui/window/TWindowSubStatusDisp.h"
#include "pso/render/TextureState.h"
#include "pso/player/TObjPlayer.h"
#include "pso/render/render_util.h"
#include "pso/ui/window/ScreenQuadDraw.h"
#include "pso/system/MatrixStack.h"

#ifdef __PSP__
#include <dolphin/os.h>
#include "pso/render/GinjaDrawUtil.h"
#include "pso/render/GinjaTexture.h"
#endif
#pragma push
#pragma fp_contract on
void TQuadSpriteSclCol::render() {
    QuadSpriteRect q;
    Vec out;
    Vec pos;
    u32 flags;
    f32 one;
    f32 sw;
    f32 sh;
    f32 cx;
    f32 cy;
    s32 i;
    QuadSpriteNode *n;
    if (queued == 0) {
        return;
    }
    flags = definition->flags;
    if (flags & 2) {
        if (flags & 4) {
            set_inverse_alpha_blend();
        } else {
            set_default_alpha_blend();
        }
    } else if (flags & 4) {
        set_inverse_color_blend();
    } else {
        set_additive_blend();
    }
    sw = screen_projection.distance;
    cx = screen_projection.center_x;
    cy = screen_projection.center_y;
    sh = sw * (480.0f / (480.0f * screen_projection.width));
    begin_effect_render();
    begin_screen_draw(1);
    set_texture_list(definition->texlist);
#ifdef __PSP__
    {
        // Diagnostics (telepipe beams drawn without their texture): what the
        // list holds at the beam texture's index, once.
        static int described;
        if (definition->texture == 24 && !described) {
            NJS_TEXLIST *list = (NJS_TEXLIST *)definition->texlist;
            described = 1;
            OSReport("sclcol: list %p (%d entries), bad %d\n", (void *)list, list != NULL ? (int)list->nbTexture : -1,
                     psp_bad_list_texture(list, 24));
            if (!psp_bad_list_texture(list, 24)) {
                GinjaSurfaceState *surface = list->textures[24].texture->surface;
                OSReport("sclcol: tex 24 id %u format %u %ux%u flags %08x pixels %p\n", (unsigned)surface->id,
                         (unsigned)surface->header.format, (unsigned)surface->header.width,
                         (unsigned)surface->header.height, (unsigned)surface->header.flags, surface->header.pixels);
            }
        }
    }
#endif
    set_draw_texture_and_color(definition->texture, definition->color);
    one = -1.0f;
    for (i = 0; i < definition->uv_count; i++) {
        const f32 *uv;
        n = lists[i].next;
        uv = definition->uvs[i];
        q.u0 = uv[0];
        q.v0 = uv[1];
        q.u1 = uv[2];
        q.v1 = uv[3];
        while (n != NULL) {
            f32 d, sx, sy, x, y, w, h;
            pos.x = n->pos.x + n->offset.x;
            pos.y = n->pos.y + n->offset.y;
            pos.z = n->pos.z + n->offset.z;
            if (n->type != 1) {
                transform_point_by_current_matrix(&pos.x, &out);
                out.y = -out.y;
            } else {
                VecCopy(&out, &pos);
            }
            if (out.z <= one || n->type == 1) {
                set_constant_material_color(n->color);
                if (n->type != 1) {
                    d = 1.0f / -out.z;
                    sx = sh * d;
                    sy = sw * d;
                    x = out.x * sx + cx;
                    y = out.y * sy + cy;
                    w = sx;
                    h = sy;
                } else {
                    h = w = 1.0f;
                    d = out.z;
                    x = out.x;
                    y = out.y;
                }
                w *= definition->width;
                h *= definition->height;
                w *= n->scale_x;
                h *= n->scale_y;
#ifdef __PSP__
                {
                    // Diagnostics (telepipe beams, texture 24 of effect_nt.gvm, drawn too wide).
                    static u32 logged;
                    if (definition->texture == 24 && (logged++ < 24 || logged % 600 == 0)) {
                        OSReport("sclcol: tex 24 at %.1f,%.1f half size %.2f x %.2f (sh %.2f sw %.2f d %.4f, proj width %.3f, "
                                 "node scale %.3f x %.3f)\n",
                                 x, y, w, h, sh, sw, d, screen_projection.width, n->scale_x, n->scale_y);
                    }
                }
#endif
                q.x0 = x - w;
                q.x1 = x + w;
                q.y0 = y - h;
                q.y1 = y + h;
                draw_textured_quad_at_depth(&q.x0, d);
            }
            n = n->next;
        }
        end_screen_draw();
    }
    end_effect_render();
    quad_sprite_reset_entries();
    set_default_alpha_blend();
}
#pragma pop

TQuadSpriteSclCol::~TQuadSpriteSclCol() {
}

const char *quad_sprite_scl_col_class_name = "TQuadSpriteSclCol";

TQuadSpriteSclCol::TQuadSpriteSclCol(TObject *parent, ParticleDefinition *sprite_definition)
    : TQuadSprite(parent, sprite_definition) {
    m_name = quad_sprite_scl_col_class_name;
}
