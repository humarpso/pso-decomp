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
    pos.x = l->pos[0];
    pos.y = l->pos[1];
    pos.z = l->pos[2];
    sceGuLight(index, GU_POINTLIGHT, GU_DIFFUSE, &pos);
    sceGuLightColor(index, GU_DIFFUSE, l->color);
    sceGuLightAtt(index, l->k[0], l->k[1], l->k[2]);
}

/* GX: colour = material * (ambient + lights). The GE: ambient light *
 * material ambient + lights * material diffuse, so both material colours get
 * GX's material colour. */
void GXSetChanAmbColor(GXChannelID chan, GXColor amb_color) {
    (void)chan;
    sceGuAmbient(psp_gx_color(amb_color));
}

void GXSetChanMatColor(GXChannelID chan, GXColor mat_color) {
    (void)chan;
    sceGuMaterial(GU_AMBIENT | GU_DIFFUSE, psp_gx_color(mat_color));
}

/* GX's front faces wind clockwise on screen. */
void GXSetCullMode(GXCullMode mode) {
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
void GXSetFog(GXFogType type, f32 startz, f32 endz, f32 nearz, f32 farz, GXColor color) {
    (void)nearz;
    (void)farz;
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
