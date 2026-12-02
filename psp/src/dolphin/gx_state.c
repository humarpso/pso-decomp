/* Dolphin SDK GX render state on the PSP: lights, the colour channels'
 * ambient and material colours, culling, fog and TLUT regions.
 *
 * Positions: GX lights are given in view space (the game transforms them),
 * and the drawing code loads GX's position matrices (model-view) as the GE's
 * model matrix with an identity view matrix, so the GE's "world" space is
 * GX's view space and the positions carry over unchanged. GX has eight
 * lights, the GE four: lights 4-7 are dropped. */

#include <string.h>

#include <pspgu.h>

#include <dolphin/gx.h>

#include "gx_internal.h"

#define PSP_LIGHTS 4

static PspGxLight *light(GXLightObj *obj) {
    return (PspGxLight *)obj;
}

void GXInitLightPos(GXLightObj *lt_obj, f32 x, f32 y, f32 z) {
    light(lt_obj)->pos[0] = x;
    light(lt_obj)->pos[1] = y;
    light(lt_obj)->pos[2] = z;
}

void GXInitLightDir(GXLightObj *lt_obj, f32 nx, f32 ny, f32 nz) {
    /* GX keeps the negated direction: the direction towards the light. */
    light(lt_obj)->dir[0] = -nx;
    light(lt_obj)->dir[1] = -ny;
    light(lt_obj)->dir[2] = -nz;
}

void GXInitLightColor(GXLightObj *lt_obj, GXColor color) {
    light(lt_obj)->color = psp_gx_color(color);
}

void GXInitLightAttnK(GXLightObj *lt_obj, f32 k0, f32 k1, f32 k2) {
    light(lt_obj)->k[0] = k0;
    light(lt_obj)->k[1] = k1;
    light(lt_obj)->k[2] = k2;
}

void GXInitLightAttnA(GXLightObj *lt_obj, f32 a0, f32 a1, f32 a2) {
    light(lt_obj)->a[0] = a0;
    light(lt_obj)->a[1] = a1;
    light(lt_obj)->a[2] = a2;
}

/* GX_LIGHT0..7 are bits; the GE numbers its lights 0-3. */
void GXLoadLightObjImm(GXLightObj *lt_obj, GXLightID id) {
    PspGxLight *l = light(lt_obj);
    ScePspFVector3 pos;
    int index = 0;
    while (index < 8 && !((u32)id & (1u << index))) {
        index++;
    }
    if (index >= PSP_LIGHTS) {
        return;
    }
    psp_gx_flush_batch();
    pos.x = l->pos[0];
    pos.y = l->pos[1];
    pos.z = l->pos[2];
    {
        /* The game's sun is a point light 10^8 units away (gjLight.c). The GE
         * keeps light parameters as 24-bit floats and lights in its own
         * precision; as a directional light (its position is then the
         * direction towards it) it lights the same, steadily, and cheaper. */
        f32 d2 = pos.x * pos.x + pos.y * pos.y + pos.z * pos.z;
        f32 k0 = l->k[0], k1 = l->k[1], k2 = l->k[2];
        if (k0 == 0.0f && k1 == 0.0f && k2 == 0.0f) {
            k0 = 1.0f; /* never set (lights 1-3): no attenuation, not 1/0 */
        }
        if (d2 > 1.0e10f) {
            f32 inv = 1.0f / __builtin_sqrtf(d2);
            pos.x *= inv, pos.y *= inv, pos.z *= inv;
            sceGuLight(index, GU_DIRECTIONAL, GU_DIFFUSE, &pos);
            sceGuLightAtt(index, 1.0f, 0.0f, 0.0f);
        } else {
            sceGuLight(index, GU_POINTLIGHT, GU_DIFFUSE, &pos);
            sceGuLightAtt(index, k0, k1, k2);
        }
    }
    sceGuLightColor(index, GU_DIFFUSE, l->color);
}

PspGxChannel psp_gx_channel = {{255, 255, 255, 255}, {0, 0, 0, 255}, 0, 0, 0, 1};

/* GX: colour = material * (ambient + lights). The drawing code gives every
 * vertex the material colour (the vertex's or this one) and has the GE take
 * its material from the vertex, so only the ambient light goes to the GE.
 * Channel 1 (GX_COLOR1, specular in the game's use) has no GE counterpart. */
static int is_channel0(GXChannelID chan) {
    return chan == GX_COLOR0 || chan == GX_ALPHA0 || chan == GX_COLOR0A0;
}

void GXSetChanAmbColor(GXChannelID chan, GXColor amb_color) {
    if (!is_channel0(chan)) {
        return;
    }
    if (chan == GX_ALPHA0) {
        psp_gx_channel.amb_color.a = amb_color.a;
    } else if (chan == GX_COLOR0) {
        GXColor c = amb_color;
        c.a = psp_gx_channel.amb_color.a;
        psp_gx_channel.amb_color = c;
    } else {
        psp_gx_channel.amb_color = amb_color;
    }
    psp_gx_state_gen++;
    psp_gx_flush_batch();
    psp_gx_send_ambient(psp_gx_color(psp_gx_channel.amb_color));
}

void GXSetChanMatColor(GXChannelID chan, GXColor mat_color) {
    if (!is_channel0(chan)) {
        return;
    }
    if (chan == GX_ALPHA0) {
        psp_gx_channel.mat_color.a = mat_color.a;
    } else if (chan == GX_COLOR0) {
        GXColor c = mat_color;
        c.a = psp_gx_channel.mat_color.a;
        psp_gx_channel.mat_color = c;
    } else {
        psp_gx_channel.mat_color = mat_color;
    }
    psp_gx_state_gen++;
}

void GXSetNumChans(u8 nChans) {
    if (psp_gx_channel.num_chans != nChans) {
        psp_gx_channel.num_chans = nChans;
        psp_gx_state_gen++;
    }
}

void GXSetChanCtrl(GXChannelID chan, GXBool enable, GXColorSrc amb_src, GXColorSrc mat_src, u32 light_mask,
                   GXDiffuseFn diff_fn, GXAttnFn attn_fn) {
    (void)amb_src;
    (void)diff_fn;
    (void)attn_fn;
    if (chan != GX_COLOR0 && chan != GX_COLOR0A0) {
        return;
    }
    psp_gx_channel.lighting = enable != 0;
    psp_gx_channel.mat_from_vertex = mat_src == GX_SRC_VTX;
    psp_gx_channel.light_mask = (u8)light_mask;
    psp_gx_state_gen++;
}

void GXInitLightSpot(GXLightObj *lt_obj, f32 cutoff, GXSpotFn spot_func) {
    (void)lt_obj;
    (void)cutoff;
    (void)spot_func;
}

/* The distance attenuation GX computes from a reference distance and brightness,
 * reduced to the GE's k0 + k1 d + k2 d^2 (the SDK's formulas). */
void GXInitLightDistAttn(GXLightObj *lt_obj, f32 ref_distance, f32 ref_brightness, GXDistAttnFn dist_func) {
    f32 k0 = 1.0f, k1 = 0.0f, k2 = 0.0f;
    if (ref_distance > 0.0f && ref_brightness > 0.0f && ref_brightness < 1.0f) {
        switch (dist_func) {
        case GX_DA_GENTLE:
            k1 = (1.0f - ref_brightness) / (ref_brightness * ref_distance);
            break;
        case GX_DA_MEDIUM:
            k1 = 0.5f * (1.0f - ref_brightness) / (ref_brightness * ref_distance);
            k2 = 0.5f * (1.0f - ref_brightness) / (ref_brightness * ref_distance * ref_distance);
            break;
        case GX_DA_STEEP:
            k2 = (1.0f - ref_brightness) / (ref_brightness * ref_distance * ref_distance);
            break;
        default:
            break;
        }
    }
    GXInitLightAttnK(lt_obj, k0, k1, k2);
}

/* GX's front faces wind clockwise on screen. */
int psp_gx_cull_mode = GX_CULL_NONE;

void GXSetCullMode(GXCullMode mode) {
    static int last = -1;
    static u32 last_epoch;
    psp_gx_cull_mode = (int)mode;
    if (last == (int)mode && last_epoch == psp_gx_state_epoch) {
        return;
    }
    last = (int)mode;
    last_epoch = psp_gx_state_epoch;
    psp_gx_flush_batch_only();
    switch (mode) {
    case GX_CULL_NONE:
        sceGuDisable(GU_CULL_FACE);
        break;
    case GX_CULL_BACK:
        sceGuFrontFace(GU_CW);
        sceGuEnable(GU_CULL_FACE);
        break;
    default: /* GX_CULL_FRONT, and GX_CULL_ALL as near as the GE gets */
        sceGuFrontFace(GU_CCW);
        sceGuEnable(GU_CULL_FACE);
        break;
    }
}

/* The GE's fog is linear in view-space distance, as GX's perspective linear
 * fog is (startz and endz are view-space distances); the exponential kinds
 * become linear over the same range. */
PspGxFog psp_gx_fog = {GX_FOG_NONE, 0.0f, 0.0f, 0.0f, 0.0f, {0, 0, 0, 0}};

void GXSetFog(GXFogType type, f32 startz, f32 endz, f32 nearz, f32 farz, GXColor color) {
    static struct {
        u32 epoch;
        int type;
        f32 startz, endz;
        GXColor color;
    } last = {0, -1, 0, 0, {0, 0, 0, 0}};
    psp_gx_fog.type = (int)type;
    psp_gx_fog.startz = startz, psp_gx_fog.endz = endz;
    psp_gx_fog.nearz = nearz, psp_gx_fog.farz = farz;
    psp_gx_fog.color = color;
    if (last.epoch == psp_gx_state_epoch && last.type == (int)type && last.startz == startz && last.endz == endz &&
        memcmp(&last.color, &color, sizeof(color)) == 0) {
        return;
    }
    last.epoch = psp_gx_state_epoch;
    last.type = (int)type;
    last.startz = startz;
    last.endz = endz;
    last.color = color;
    psp_gx_flush_batch_only(); /* the deferred draws keep their fog (gx_draw.c) */
    if (type == GX_FOG_NONE || endz <= startz) {
        sceGuDisable(GU_FOG);
        return;
    }
    sceGuFog(startz, endz, psp_gx_color(color) & 0x00FFFFFF);
    sceGuEnable(GU_FOG);
}

/* TLUT regions are GX's palette slots in texture memory; the texture code
 * reads back the address and size kept here. */
void GXInitTlutRegion(GXTlutRegion *region, u32 tmem_addr, GXTlutSize tlut_size) {
    u32 *r = (u32 *)region;
    r[0] = tmem_addr;
    r[1] = (u32)tlut_size;
    r[2] = 0;
    r[3] = 0;
}
