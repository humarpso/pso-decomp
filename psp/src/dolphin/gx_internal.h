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
/* The 640x480 layout on the 16:9 screen (gx_draw.c). */
int psp_ui_anchor_active(void);
f32 psp_ui_anchor_offset(void);
/* gx_draw.c: GE draws and GX primitives since the last call (the frame report in gx.c). */
void psp_gx_draw_stats(u32 *draws, u32 *prims);

/* Bumped whenever the GE state is not known (a new frame, a system dialog):
 * the state setters that skip unchanged values send them again. */
extern u32 psp_gx_state_epoch;

/* Hardware diagnostics, cycled with L+R+SELECT (gx.c): 0 off, 1 write the
 * data cache back before every draw, 2 palettes as 8888, 3 texture cache
 * flush and texture rebind before every draw, 4 texture cache flush before
 * every palette load. */
extern int psp_gx_debug_mode;
/* gx.c: draws the list so far and waits for the GE, keeping the vertices
 * (diagnostic mode 5). */
void psp_gx_drain(void);
/* gx_texture.c: logs palettes and indexed textures that change in memory
 * without being loaded again (a diagnostic, every few frames). */
void psp_gx_watch_memory(void);
/* Diagnostic: L+R arms a dump of every GE register right after the
 * next draw with TLUT psp_gx_dump_tlut (the status panel's, 68). */
extern int psp_gx_dump_armed, psp_gx_dump_pending;
/* Diagnostic: L+R logs every 2D/immediate draw of the next frame. */
extern int psp_gx_trace_frame;
#define PSP_GX_DUMP_TLUT 68
void psp_gx_dump_ge_state(void);
/* gx_texture.c: the bound texture, if an indexed 8-bit one with a 16-bit
 * palette (the self-test's subject). */
int psp_gx_bound_t8(const u8 **image, int *width, int *height, const u16 **clut, int *entries);
/* gx.c: draws that texture one texel a pixel into spare VRAM, reads it back
 * and logs which palette entry each sampled texel came out as. */
void psp_gx_selftest_bound(void);
/* gx.c: draws `count` vertices again into spare VRAM (cleared to black)
 * with the GE state as it is, then with nearest filtering, blending off and
 * REPLACE in turn, and logs the colours each produced. */
void psp_gx_replay_test(const void *vertices, int count, int prim, int vtype);

#endif
