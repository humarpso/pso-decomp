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
/* The same without sending the deferred model draws: for the GX calls whose
 * state those draws keep with them (blend, alpha test, depth, cull, the
 * model matrix). */
void psp_gx_flush_batch_only(void);
/* Model draws deferred and sorted by texture (gx_draw.c): the game's static
 * scene draws between begin and end. Any GX call that sends state the
 * deferred draws do not keep (psp_gx_flush_batch) sends them first. */
void psp_gx_defer_begin(void);
void psp_gx_defer_end(void);
/* The deferred draws' report line (gx.c's frame report, over `frames`). */
void psp_gx_defer_report(u32 frames);
/* gx_texture.c: a texture map's object, saved and put back (32 bytes). */
void psp_gx_map_get(int map, u32 out[8]);
void psp_gx_map_set(int map, const u32 in[8]);
/* gx_state.c: the cull mode last set (the deferred draws keep it). */
extern int psp_gx_cull_mode;
/* gx_state.c: the fog last set (the deferred draws keep it). */
typedef struct {
    int type;
    f32 startz, endz, nearz, farz;
    GXColor color;
} PspGxFog;
extern PspGxFog psp_gx_fog;
/* sceGuAmbient, sent only when it changes (gx_draw.c). */
void psp_gx_send_ambient(u32 color);
/* gx.c: the projection for the draw about to be sent: the game's own for
 * screen-space draws, its near plane pushed out for the 3D world's (the
 * GE's 16-bit depth buffer). Ends the batch when it changes. */
void psp_gx_use_projection(int world);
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

/* Performance experiments, cycled with SELECT (gx.c): 0 none, 1 no
 * texturing, 2 no converted-model draws on the GE (their CPU work stays),
 * 3 textures drawn from RAM (no VRAM copies), 4 the scene's draws not
 * deferred and sorted. */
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

#endif
