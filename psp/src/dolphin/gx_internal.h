/* Shared pieces of the GX implementation on the PSP (gx*.c). */

#ifndef PSP_GX_INTERNAL_H
#define PSP_GX_INTERNAL_H

#include <pspgu.h>

#include <dolphin/gx.h>

/* The game draws into the GameCube's 640x480 frame; the PSP's is 480x272. */
#define GX_EFB_WIDTH 640
#define GX_EFB_HEIGHT 480
#define PSP_SCREEN_WIDTH 480
#define PSP_SCREEN_HEIGHT 272
#define PSP_SCALE_X ((f32)PSP_SCREEN_WIDTH / GX_EFB_WIDTH)
#define PSP_SCALE_Y ((f32)PSP_SCREEN_HEIGHT / GX_EFB_HEIGHT)

/* GX colors are {r, g, b, a} bytes; the GE takes 0xAABBGGRR. */
static inline u32 psp_gx_color(GXColor c) {
    return (u32)c.r | (u32)c.g << 8 | (u32)c.b << 16 | (u32)c.a << 24;
}

/* GX light objects are 64 bytes the game allocates; this is what they hold here. */
typedef struct {
    f32 pos[3];
    f32 dir[3];
    u32 color;    /* GE color */
    f32 k[3];     /* distance attenuation k0 + k1 d + k2 d^2 */
    f32 a[3];     /* angle attenuation */
} PspGxLight;

/* Colour channel 0 (GX_COLOR0/GX_ALPHA0), what the drawing code needs of it. */
typedef struct {
    GXColor mat_color;   /* GXSetChanMatColor */
    GXColor amb_color;   /* GXSetChanAmbColor */
    u8 lighting;         /* GXSetChanCtrl */
    u8 mat_from_vertex;
    u8 light_mask;
    u8 num_chans;        /* GXSetNumChans */
} PspGxChannel;

extern PspGxChannel psp_gx_channel;

/* gx.c: vertex memory for the GE, from a ring that drawing refills each frame. */
void *psp_gx_vertex_memory(u32 bytes);
/* Draws the display list so far when it is nearly full (gx.c). */
void psp_gx_reserve_list(void);

/* gx_texture.c: points the GE at texture map `map` (GX_TEXMAP0..7); 0 when none is loaded. */
int psp_gx_bind_texture(int map);
/* gx_texture.c: what decides texture map `map`'s binding (its texture object
 * and palette version), for telling whether two draws can share one batch. */
void psp_gx_texture_signature(int map, u32 sig[8]);

/* gx_draw.c: consecutive primitives drawn with the same state are sent to
 * the GE as one draw. Every GX call that sends GE state or matrices sends
 * the batch first, so the GE sees commands in the order the game made them. */
void psp_gx_flush_batch(void);
/* sceGuAmbient, sent only when it changes (gx_draw.c). */
void psp_gx_send_ambient(u32 color);
/* gx.c: the projection for the draw about to be sent: the game's own for
 * screen-space draws, its near plane pushed out for the 3D world's (the
 * GE's 16-bit depth buffer). Ends the batch when it changes. */
void psp_gx_use_projection(int world);
/* The near plane the world's projection moved out to (0: the game's own). */
f32 psp_gx_world_near(void);
/* The 640x480 layout on the 16:9 screen (gx_draw.c). */
int psp_ui_anchor_active(void);
f32 psp_ui_anchor_offset(void);
/* gx_draw.c: GE draws and GX primitives since the last call (the frame report in gx.c). */
void psp_gx_draw_stats(u32 *draws, u32 *prims);

/* Bumped whenever the GE state is not known (a new frame, a system dialog):
 * the state setters that skip unchanged values send them again. */
extern u32 psp_gx_state_epoch;
/* Bumped by every GX call that changes what a converted model list's state
 * setup reads (the TEV's first stage, texture maps and palettes, colour
 * channel 0): call_ge_list skips the setup while it stays put. */
extern u32 psp_gx_state_gen;

/* Performance experiments, cycled with L+R+SELECT in profiled builds (gx.c): 0 none, 1 no
 * texturing, 2 no converted-model draws on the GE (their CPU work stays),
 * 3 textures drawn from RAM (no VRAM copies). */
extern int psp_gx_experiment;
/* VRAM past the frame buffers and the depth buffer (gx.c: 4 x 272 KB),
 * for textures (gx_texture.c), and the GE frame count they age by. */
#define PSP_VRAM_TEXTURES_START 0x110000u
#define PSP_VRAM_TEXTURES_END 0x200000u
extern u32 psp_gx_frame_count;
/* gx_texture.c: forgets the textures copied to VRAM (a system dialog needs
 * the space; the GE is idle). */
void psp_gx_vram_textures_reset(void);

/* gx_texture.c: texture binds since the last call (the frame report). */
u32 psp_gx_take_bind_count(void);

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
    s16 uv_orig[2];  /* ... as converted: the game scrolls them by adding to the list;
                      * GE_LIST_UV_BASE: what the u16 coordinates are above */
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
#define GE_LIST_POS16 32   /* s16 positions: PspGeListPos16 follows the header */
#define GE_LIST_UV_BASE 64 /* u16 texture coordinates above uv_orig */
#define GE_LIST_CUTTABLE 128 /* an area scene block with long edges: its bounding sphere at 48 */

/* GE_LIST_POS16: a position is offset + value * step (the GE reads s16
 * positions as value / 32768: the model matrix takes the rest). */
typedef struct {
    f32 offset[3];
    f32 step;
} PspGeListPos16;
#define GE_LIST_POS16_AT 32
/* GE_LIST_CUTTABLE: the block's bounding sphere, centre (x, y, z) and
 * radius, in the model's coordinates. */
#define GE_LIST_BOUNDS_AT 48

/* gx_cut.c: the pool, reserved before the arena takes the free memory. */
void psp_gx_cut_reserve_memory(void);
/* gx_cut.c: draws a GE_LIST_CUTTABLE block near the camera with the big
 * triangles the GE would drop cut (mv: its model-view matrix; model: the
 * model matrix the GE has for it, a 16-bit block's scaled one). Returns 0
 * when the block is to be called as it is. */
int psp_gx_cut_draw(const PspGeList *h, f32 (*mv)[4], f32 (*model)[4]);
/* gx_cut.c: since the last call, blocks drawn near the camera, blocks drawn
 * cut, triangles the GE would have dropped, the pieces drawn for them, and
 * blocks drawn whole for want of room. */
void psp_gx_cut_take_stats(u32 *near, u32 *cut_blocks, u32 *dropped, u32 *pieces, u32 *full);
/* After an immediate-mode primitive (vertices in model space, mv the model
 * view matrix): draws again as pieces each of its triangles the GE drops. */
int psp_gx_cut_immediate(int ge_prim, const void *verts, int count, u32 vtype, f32 (*mv)[4]);
/* gx.c: the 3D world's projection (the GE's layout) and the normalised
 * coordinates x0, x1, y0, y1 within which the GE keeps a vertex. */
const ScePspFMatrix4 *psp_gx_world_projection(f32 limits[4]);

#endif
