/* Dolphin SDK GX on the PSP, drawn with the GE through pspGu: the display
 * set-up, the frame (GXCopyDisp ends one), the transform state the game sets
 * and reads back, and the calculations GX does on the CPU. Lighting and the
 * other render state are in gx_state.c.
 *
 * The display: three 16-bit (565) colour buffers and a 16-bit depth buffer
 * in VRAM, 1.1 MB. With three, the next frame draws into a free buffer while
 * the last one waits for its vblank, so the CPU never waits for one. The GE's
 * display lists live in the FIFO buffer the game gives GXInit (on the
 * GameCube, GX's command FIFO), split in two: one is built while the other
 * draws, so they cost no memory of their own.
 *
 * The game draws in the GameCube's 640x480 frame; the viewport and scissor
 * scale it to the PSP's 480x272 (stretched to the full screen). */

#include "psp_loading.h"
#include <malloc.h>
#include <string.h>

#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <pspgu.h>
#include <pspkernel.h>

#include <dolphin/gx.h>
#include <dolphin/os.h>

#include "gx_internal.h"
#include "psp_profile.h"

#define FRAME_STRIDE 512
#define FRAME_BYTES (FRAME_STRIDE * PSP_SCREEN_HEIGHT * 2)

static GXFifoObj fifo;
static const ScePspFMatrix4 identity_matrix = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
static u32 *lists[2];
static u32 list_size;
static int list_index;
/* The colour buffers (VRAM offsets; the depth buffer sits between them):
 * the one drawn to, the one swapped in last (on screen from the vblank after
 * psp_gx_swap_vcount) and the one shown before it. */
static const u32 frame_buffers[3] = {0, FRAME_BYTES, 3 * FRAME_BYTES};
static int draw_index, queued_index = 1;
static void *draw_buffer;
static u32 previous_swap_vcount;

void psp_card_frame(void); /* card.c: saves the card once the game stops writing */
void psp_memory_frame(void); /* memory_report.c: the periodic memory report */
static u32 clear_color;
static u32 clear_depth;

/* Vertices for the GE, written by the drawing code (gx_draw.c) and read when
 * the list draws. When a frame needs more than the ring holds, the list so
 * far is drawn and the ring starts over. */
#define VERTEX_RING_BYTES (384u << 10)
/* Room left in a display list for one more draw's commands (state, texture,
 * matrices, the draw itself): past it the list is drawn and started again. */
#define LIST_HEADROOM (16u << 10)
static u8 *vertex_ring;
static u32 vertex_used;

u32 psp_gx_state_epoch;
u32 psp_gx_frame_count; /* frames whose drawing the GE has finished, plus one */
int psp_gx_experiment;

void psp_fps_toggle(void); /* loading_indicator.c */
void psp_fps_draw(void *top, int stride, int format);

/* SELECT alone toggles the frame rate counter (any build); in profiled
 * builds, L+R+SELECT cycles the performance experiments. */
static void debug_input(void) {
    static const char *const names[4] = {"none", "no texturing", "no converted-model draws on the GE",
                                         "textures drawn from RAM"};
    static u32 held;
    SceCtrlData ctrl;
    u32 buttons;
    const u32 watched = PSP_CTRL_SELECT | PSP_CTRL_START | PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER;
    if (sceCtrlPeekBufferPositive(&ctrl, 1) < 0) {
        return;
    }
    buttons = ctrl.Buttons & watched;
    if (buttons != held && (buttons & PSP_CTRL_SELECT) && !(held & PSP_CTRL_SELECT)) {
        if (buttons == PSP_CTRL_SELECT) {
            psp_fps_toggle();
        }
#ifdef PSO_PSP_PROFILE
        else if (buttons == (PSP_CTRL_SELECT | PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER)) {
            psp_gx_experiment = (psp_gx_experiment + 1) % 4;
            OSReport("GX experiment %d: %s\n", psp_gx_experiment, names[psp_gx_experiment]);
            GXInvalidateTexAll(); /* the texture settings again with the new mode */
        }
#endif
    }
    (void)names;
    held = buttons;
}
/* The vblank count when the last frame was swapped: it shows from the next
 * vblank (swap_buffers). */
static u32 psp_gx_swap_vcount;

/* ---------------------------------------------------------------------------
 * Kicking the GE
 *
 * pspGu tells the GE how far a direct list goes (sceGeListUpdateStallAddr)
 * after every draw and list call: a system call each, ~800 a frame. Here the
 * GE is told only once KICK_BYTES more of the list are ready (1 KB: some 30
 * model draws, so it keeps up with the CPU instead of catching up at the
 * frame's end), and always at
 * the list's end (finish). It only ever runs later than it did, never ahead
 * of the CPU, so what it reads is still there.
 * ------------------------------------------------------------------------- */

#define KICK_BYTES (1u << 10)
static int kick_force;
static const u8 *kicked;

int __real_sceGeListUpdateStallAddr(int qid, void *stall);
int __wrap_sceGeListUpdateStallAddr(int qid, void *stall) {
    const u8 *p = (const u8 *)stall;
    if (!kick_force && kicked != NULL && p >= kicked && (u32)(p - kicked) < KICK_BYTES) {
        return 0;
    }
    kicked = p;
    return __real_sceGeListUpdateStallAddr(qid, stall);
}

/* Whether this frame's list already went on in the other buffer once since
 * the GE was last idle (flush_list). */
static int list_switched;

/* Ends the list and waits until the GE has drawn it (and any list before
 * it): both list buffers and the vertex ring are free again. */
static void finish_list(void) {
    kick_force = 1;
    sceGuFinish();
    kick_force = 0;
    sceGuSync(0, 0);
    list_switched = 0;
}

static void begin_list(void) {
    kicked = NULL;
    sceGuStart(GU_DIRECT, lists[list_index]);
    sceGuDrawBuffer(GU_PSM_5650, draw_buffer, FRAME_STRIDE);
    psp_gx_state_epoch++; /* send all state again in the new list */
}

/* Shows the buffer just drawn from the next vblank and draws the next frame
 * into the one shown before the last swap, once the last swap is on screen
 * (it is, unless two frames end within one vblank). */
static void swap_buffers(void) {
    int next = 3 - draw_index - queued_index;
    sceDisplaySetFrameBuf((u8 *)sceGeEdramGetAddr() + frame_buffers[draw_index], FRAME_STRIDE,
                          PSP_DISPLAY_PIXEL_FORMAT_565, PSP_DISPLAY_SETBUF_NEXTFRAME);
    previous_swap_vcount = psp_gx_swap_vcount;
    psp_gx_swap_vcount = (u32)sceDisplayGetVcount();
    while ((u32)sceDisplayGetVcount() == previous_swap_vcount) {
        sceDisplayWaitVblankStart();
    }
    queued_index = draw_index;
    draw_index = next;
    draw_buffer = (void *)frame_buffers[draw_index];
}

/* Draws what the list holds so far and goes on, within the frame. A full
 * list hands itself to the GE and the frame goes on in the other buffer,
 * whose list (the last frame's) the GE has drawn: the CPU does not wait.
 * Only a full vertex ring, or the other buffer still in use, waits for the
 * GE, as both mean reusing memory it may still read. */
static void flush_list(const char *why, int vertices_full) {
    static int reported;
    psp_gx_flush_batch();
    if (reported < 4) {
        OSReport("GX: %s, drawing the list mid-frame\n", why);
        reported++;
    }
    if (!vertices_full && !list_switched) {
        kick_force = 1;
        sceGuFinish();
        kick_force = 0;
        list_switched = 1;
        list_index ^= 1;
        begin_list();
        return;
    }
    PSP_PROF_PUSH("gx: wait for the GE (list full)");
    finish_list();
    PSP_PROF_POP();
    vertex_used = 0;
    begin_list();
}

void *psp_alloc_block(const char *name, u32 size, u32 align); /* os.c */
void psp_scene_take_stats(u32 *drawn, u32 *unflagged, u32 *off_screen, u32 *fogged); /* TScene.cpp */
void psp_ginja_take_stats(u32 *drawn, u32 *culled); /* GinjaMaterial.cpp */
void psp_particle_take_stats(u32 *out); /* TParticleCtrl.cpp */

/* Called by OSInit before the arena takes the free memory. */
void __GXReserveMemory(void) {
    if (vertex_ring == NULL) {
        vertex_ring = (u8 *)psp_alloc_block("GX vertices", VERTEX_RING_BYTES, 64);
    }
    if (vertex_ring == NULL) {
        OSPanic(__FILE__, __LINE__, "GX: no memory for vertices\n");
    }
    psp_gx_cut_reserve_memory();
}

/* For draws that bring their own vertices (the converted models' GE lists). */
void psp_gx_reserve_list(void) {
    if ((u32)sceGuCheckList() + LIST_HEADROOM > list_size) {
        flush_list("display list full", 0);
    }
}

void *psp_gx_vertex_memory(u32 bytes) {
    void *p;
    /* Word alignment is all float vertices need; keeping allocations
     * back to back lets consecutive primitives share one draw (gx_draw.c). */
    bytes = (bytes + 3) & ~3u;
    if (bytes > VERTEX_RING_BYTES) {
        return NULL;
    }
    if (vertex_used + bytes > VERTEX_RING_BYTES) {
        flush_list("vertex ring full", 1);
    } else if ((u32)sceGuCheckList() + LIST_HEADROOM > list_size) {
        /* The lists sit in the game's FIFO buffer, right below its heap: a
         * list that ran past its end would write GE commands over the heap. */
        flush_list("display list full", 0);
    }
    p = vertex_ring + vertex_used;
    vertex_used += bytes;
    return p;
}

static f32 viewport[6] = {0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 1.0f};
/* GXGetProjectionv's layout: type, then the six coefficients GX keeps. */
static f32 projection[7];
static GXTlutRegionCallback tlut_region_callback;

GXFifoObj *GXInit(void *base, u32 size) {
    uaddr start = ((uaddr)base + 63) & ~(uaddr)63;
    list_size = (u32)((size - (start - (uaddr)base)) / 2) & ~63u;
    lists[0] = (u32 *)start;
    lists[1] = (u32 *)(start + list_size);
    list_index = 0;
    memset(&fifo, 0, sizeof(fifo));

    OSReport("GXInit: FIFO %p, %u bytes\n", base, (unsigned)size);
    sceGuInit();
    OSReport("GXInit: sceGuInit done\n");
    begin_list();
    sceGuDrawBuffer(GU_PSM_5650, (void *)0, FRAME_STRIDE);
    sceGuDispBuffer(PSP_SCREEN_WIDTH, PSP_SCREEN_HEIGHT, (void *)FRAME_BYTES, FRAME_STRIDE);
    sceGuDepthBuffer((void *)(2 * FRAME_BYTES), FRAME_STRIDE);
    sceGuOffset(2048 - PSP_SCREEN_WIDTH / 2, 2048 - PSP_SCREEN_HEIGHT / 2);
    sceGuViewport(2048, 2048, PSP_SCREEN_WIDTH, PSP_SCREEN_HEIGHT);
    sceGuDepthRange(0, 65535);
    sceGuScissor(0, 0, PSP_SCREEN_WIDTH, PSP_SCREEN_HEIGHT);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuEnable(GU_CLIP_PLANES);
    sceGuDepthFunc(GU_LEQUAL);
    sceGuEnable(GU_DEPTH_TEST);
    sceGuShadeModel(GU_SMOOTH);
    sceGuColorMaterial(GU_AMBIENT | GU_DIFFUSE);
    sceGuSetMatrix(GU_VIEW, &identity_matrix);
    sceGuSetMatrix(GU_MODEL, &identity_matrix);
    sceGuSetMatrix(GU_PROJECTION, &identity_matrix);
    sceGuClearColor(0);
    sceGuClearDepth(65535);
    sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
    OSReport("GXInit: waiting for the GE\n");
    finish_list();
    OSReport("GXInit: waiting for a vertical blank\n");
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
    begin_list();
    OSReport("GX: display lists of %u KB in the FIFO buffer\n", (unsigned)(list_size >> 10));
    return &fifo;
}

/* ---------------------------------------------------------------------------
 * The frame
 * ------------------------------------------------------------------------- */

void GXSetCopyClear(GXColor clear_clr, u32 clear_z) {
    clear_color = psp_gx_color(clear_clr);
    clear_depth = (clear_z & 0xFFFFFF) >> 8; /* GX's 24-bit depth in the GE's 16 bits */
}

/* The end of a frame: the GameCube copies the frame to the display buffer.
 * Here the list is drawn and the buffers swapped (at the next vertical blank),
 * and the next frame's list starts, cleared when the game asks. */
static unsigned frames;

/* Every REPORT_FRAMES frames: the average and worst time between frames,
 * and how many GE draws and GX primitives a frame had on average:
 *   perf: 24.3 fps (avg 41.1 ms, worst 66.7 ms), 38 draws / 412 primitives a frame */
#define REPORT_FRAMES 120

static void frame_report(void) {
    static u32 last, total, worst, count, draws_total, prims_total, binds_total;
    u32 now = sceKernelGetSystemTimeLow(), draws, prims, binds = psp_gx_take_bind_count();
    psp_gx_draw_stats(&draws, &prims);
    if (last != 0) {
        u32 dt = now - last;
        total += dt;
        worst = dt > worst ? dt : worst;
        draws_total += draws;
        binds_total += binds;
        prims_total += prims;
        if (++count == REPORT_FRAMES) {
            u32 avg = total / count;
            u32 cut_near, cut_blocks, cut_dropped, cut_pieces, cut_full;
            OSReport("perf: %u.%u fps (avg %u.%u ms, worst %u.%u ms), %u draws / %u primitives / %u texture binds a frame\n",
                     avg ? 1000000u / avg : 0, avg ? (10000000u / avg) % 10 : 0, avg / 1000, avg / 100 % 10,
                     worst / 1000, worst / 100 % 10, draws_total / count, prims_total / count, binds_total / count);
            psp_gx_cut_take_stats(&cut_near, &cut_blocks, &cut_dropped, &cut_pieces, &cut_full);
            if (cut_near != 0) {
                OSReport("perf: cut triangles a frame: %u blocks near the camera, %u cut, %u triangles the GE would "
                         "drop, %u pieces; %u blocks left whole (no room) in %u frames\n",
                         cut_near / count, cut_blocks / count, cut_dropped / count, cut_pieces / count, cut_full, count);
            }
            {
                u32 drawn, unflagged, off_screen, fogged;
                psp_scene_take_stats(&drawn, &unflagged, &off_screen, &fogged);
                if (drawn + unflagged + off_screen + fogged != 0) {
                    OSReport("perf: map objects a frame: %u drawn, %u skipped by the cull pass, %u off screen, %u past "
                             "the fog\n",
                             drawn / count, unflagged / count, off_screen / count, fogged / count);
                }
            }
            {
                u32 drawn, culled;
                psp_ginja_take_stats(&drawn, &culled);
                if (drawn + culled != 0) {
                    OSReport("perf: object nodes a frame: %u drawn, %u off screen\n", drawn / count, culled / count);
                }
            }
            {
                u32 p[7];
                psp_particle_take_stats(p);
                if (p[0] + p[6] != 0) {
                    /* totals over the period: rare events (an explosion) stay visible */
                    OSReport("perf: particles in %u frames: %u emitter runs (%u one-shot, %u of those empty), %u cut by "
                             "distance, %u ballistic made, %u dropped (heap full), %u ballistic draws\n",
                             count, p[0], p[1], p[2], p[3], p[4], p[5], p[6]);
                }
            }
            total = worst = count = draws_total = prims_total = binds_total = 0;
        }
    }
    last = now;
}

#ifdef PSO_PSP_TRACE
void psp_check_texture_table(void); /* GinjaTextureTable.cpp */
void psp_check_heap_guard(void);    /* SystemBootInit.cpp */
#endif

void psp_net_poll(void); /* network/avetcp.cpp */

void GXCopyDisp(void *dest, GXBool clear) {
    (void)dest;
    psp_gx_flush_batch();
#ifdef PSO_PSP_TRACE
    psp_check_heap_guard();
    psp_check_texture_table();
#endif
    if (frames < 5 || frames % 300 == 0) {
        OSReport("GXCopyDisp: frame %u\n", frames);
    }
    frames++;
    frame_report();
    psp_net_poll(); /* the game's sockets: once a frame, on the game thread */
#ifdef PSO_PSP_PROFILE
    psp_prof_frame();
#endif
    {
        /* A list that grew past its end has written GE commands over the
         * heap above the FIFO buffer: say so (once), whoever emitted them. */
        static int overran;
        u32 used = (u32)sceGuCheckList();
        if (used > list_size && !overran) {
            overran = 1;
            OSReport("GX: display list overran its %u KB by %u bytes (heap above it damaged)\n",
                     (unsigned)(list_size >> 10), (unsigned)(used - list_size));
        }
    }
    PSP_PROF_PUSH("gx: wait for the GE (frame end)");
    finish_list();
    PSP_PROF_POP();
    psp_gx_frame_count++;
    psp_fps_draw((void *)(((uaddr)sceGeEdramGetAddr() + frame_buffers[draw_index]) | 0x40000000u), FRAME_STRIDE,
                 PSP_DISPLAY_PIXEL_FORMAT_565);
    psp_loading_present((void *)(((uaddr)sceGeEdramGetAddr() + frame_buffers[draw_index]) | 0x40000000u), FRAME_STRIDE,
                        PSP_DISPLAY_PIXEL_FORMAT_565);
    PSP_PROF_PUSH("gx: swap buffers");
    swap_buffers();
    PSP_PROF_POP();
    list_index ^= 1;
    vertex_used = 0;
    begin_list();
    debug_input();
    psp_card_frame();
    psp_memory_frame();
    psp_loading_frame();
    if (clear) {
        sceGuClearColor(clear_color);
        sceGuClearDepth(clear_depth);
        sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
    }
}

/* ---------------------------------------------------------------------------
 * System dialogs (the savedata utility)
 * ------------------------------------------------------------------------- */

/* Where the game's last finished frame is kept while a dialog shows over it:
 * VRAM after the depth buffer, which nothing else uses. */
#define DIALOG_BACKDROP_OFFSET (4 * FRAME_BYTES)

static void *vram(u32 offset) {
    return (u8 *)sceGeEdramGetAddr() + offset;
}

/* Runs a system dialog to its end, the way the PSPSDK samples do: every frame
 * the screen is redrawn (here: the game's last frame), the dialog steps and
 * draws over it, and the buffers swap at the vertical blank. step returns
 * nonzero while the dialog runs. The game's frame in progress is drawn first;
 * its list starts again afterwards. */
void psp_gx_run_dialog(int (*step)(void *), void *context) {
    u32 shown = frame_buffers[queued_index];
    psp_gx_flush_batch();
    finish_list();
    psp_gx_vram_textures_reset(); /* the backdrop goes where textures were */
    sceGuStart(GU_DIRECT, lists[list_index]);
    sceGuCopyImage(GU_PSM_5650, 0, 0, PSP_SCREEN_WIDTH, PSP_SCREEN_HEIGHT, FRAME_STRIDE, vram(shown), 0, 0,
                   FRAME_STRIDE, vram(DIALOG_BACKDROP_OFFSET));
    sceGuTexSync();
    finish_list();
    for (;;) {
        sceGuStart(GU_DIRECT, lists[list_index]);
        sceGuDrawBuffer(GU_PSM_5650, draw_buffer, FRAME_STRIDE);
        sceGuCopyImage(GU_PSM_5650, 0, 0, PSP_SCREEN_WIDTH, PSP_SCREEN_HEIGHT, FRAME_STRIDE,
                       vram(DIALOG_BACKDROP_OFFSET), 0, 0, FRAME_STRIDE, vram((uaddr)draw_buffer));
        sceGuTexSync();
        finish_list();
        if (!step(context)) {
            break;
        }
        sceDisplayWaitVblankStart();
        swap_buffers();
        psp_loading_frame(); /* the dialog's frames: no spinner over it */
    }
    vertex_used = 0;
    begin_list();
}

/* Lists are drawn at GXCopyDisp, where the CPU waits for them. */
void GXDrawDone(void) {
}

void GXPixModeSync(void) {
}

/* The copy's source, destination and filters are the GameCube's video
 * hardware (deflicker, anti-aliasing); the PSP shows its frame as it is. */
void GXSetDispCopySrc(u16 left, u16 top, u16 wd, u16 ht) {
    (void)left;
    (void)top;
    (void)wd;
    (void)ht;
}

void GXSetDispCopyDst(u16 wd, u16 ht) {
    (void)wd;
    (void)ht;
}

void GXSetCopyFilter(GXBool aa, const u8 sample_pattern[12][2], GXBool vf, const u8 vfilter[7]) {
    (void)aa;
    (void)sample_pattern;
    (void)vf;
    (void)vfilter;
}

/* The PSP's frame buffer format is fixed (565 colour, 16-bit depth). */
void GXSetPixelFmt(GXPixelFmt pix_fmt, GXZFmt16 z_fmt) {
    (void)pix_fmt;
    (void)z_fmt;
}

/* The SDK's GXAdjustForOverscan (GXFrameBuf.c): a render mode with a border. */
void GXAdjustForOverscan(GXRenderModeObj *rmin, GXRenderModeObj *rmout, u16 hor, u16 ver) {
    u16 hor2 = hor * 2;
    u16 ver2 = ver * 2;
    u32 verf;
    if (rmin != rmout) {
        *rmout = *rmin;
    }
    rmout->fbWidth = rmin->fbWidth - hor2;
    verf = (ver2 * rmin->efbHeight) / (u32)rmin->xfbHeight;
    rmout->efbHeight = rmin->efbHeight - verf;
    if (rmin->xFBmode == VI_XFBMODE_SF && (rmin->viTVmode & 2) != 2) {
        rmout->xfbHeight = rmin->xfbHeight - ver;
    } else {
        rmout->xfbHeight = rmin->xfbHeight - ver2;
    }
    rmout->viWidth = rmin->viWidth - hor2;
    rmout->viHeight = rmin->viHeight - ver2;
    rmout->viXOrigin = rmin->viXOrigin + hor;
    rmout->viYOrigin = rmin->viYOrigin + ver;
}

/* ---------------------------------------------------------------------------
 * Transform state
 * ------------------------------------------------------------------------- */

/* GX's scissor box offset moves what is drawn as well as the scissor box:
 * screen positions end up the offset less (the radar draws its map around
 * the screen's centre and offsets it into its corner). */
static s32 scissor_offset[2];
static u32 scissor_box[4] = {0, 0, 640, 480};

void GXSetScissor(u32 left, u32 top, u32 wd, u32 ht);
static void send_viewport(void);

void GXSetScissorBoxOffset(s32 x_off, s32 y_off) {
    if (x_off == scissor_offset[0] && y_off == scissor_offset[1]) {
        return;
    }
    scissor_offset[0] = x_off;
    scissor_offset[1] = y_off;
    psp_gx_flush_batch();
    send_viewport();
    GXSetScissor(scissor_box[0], scissor_box[1], scissor_box[2], scissor_box[3]);
}

void GXSetViewport(f32 left, f32 top, f32 wd, f32 ht, f32 nearz, f32 farz) {
    static f32 last[6];
    static u32 last_epoch;
    f32 now[6];
    now[0] = left, now[1] = top, now[2] = wd, now[3] = ht, now[4] = nearz, now[5] = farz;
    if (last_epoch == psp_gx_state_epoch && memcmp(last, now, sizeof(now)) == 0) {
        return;
    }
    memcpy(last, now, sizeof(now));
    last_epoch = psp_gx_state_epoch;
    psp_gx_flush_batch();
    viewport[0] = left;
    viewport[1] = top;
    viewport[2] = wd;
    viewport[3] = ht;
    viewport[4] = nearz;
    viewport[5] = farz;
    send_viewport();
}

/* The viewport's centre and size in the PSP's frame (the GE's screen is
 * centred on 2048), less the scissor box offset. */
/* A UI object drawing through an offset viewport (the radar's map) is
 * placed like the rest of the 2D layout: the layout keeps its proportions
 * in the middle of the screen, moved by the object's anchor (gx_draw.c). */
static int ui_offset_view(void) {
    return psp_ui_anchor_active() && (scissor_offset[0] != 0 || scissor_offset[1] != 0);
}

static f32 ui_layout_x(f32 x) {
    return PSP_SCREEN_WIDTH / 2 + (x + psp_ui_anchor_offset() - 320.0f) * ((f32)PSP_SCREEN_HEIGHT / 480.0f);
}

/* The GE's viewport (centre and size, in its 4096-pixel space), for gx_cut.c. */
static int ge_viewport[4] = {2048, 2048, PSP_SCREEN_WIDTH, PSP_SCREEN_HEIGHT};

static void send_viewport(void) {
    f32 left = viewport[0] - (f32)scissor_offset[0], top = viewport[1] - (f32)scissor_offset[1];
    f32 wd = viewport[2], ht = viewport[3];
    int centre_x = ui_offset_view() ? (int)ui_layout_x(left + wd / 2) : (int)((left + wd / 2) * PSP_SCALE_X);
    ge_viewport[0] = 2048 - PSP_SCREEN_WIDTH / 2 + centre_x;
    ge_viewport[1] = 2048 - PSP_SCREEN_HEIGHT / 2 + (int)((top + ht / 2) * PSP_SCALE_Y);
    ge_viewport[2] = (int)(wd * PSP_SCALE_X);
    ge_viewport[3] = (int)(ht * PSP_SCALE_Y);
    sceGuViewport(ge_viewport[0], ge_viewport[1], ge_viewport[2], ge_viewport[3]);
    sceGuDepthRange((int)(viewport[4] * 65535.0f), (int)(viewport[5] * 65535.0f));
}


void GXSetScissor(u32 left, u32 top, u32 wd, u32 ht) {
    f32 sx = (f32)((s32)left - scissor_offset[0]), sy = (f32)((s32)top - scissor_offset[1]);
    int x0 = (int)(sx * PSP_SCALE_X), y0 = (int)(sy * PSP_SCALE_Y);
    int x1 = (int)((sx + wd) * PSP_SCALE_X + 0.5f), y1 = (int)((sy + ht) * PSP_SCALE_Y + 0.5f);
    if (ui_offset_view()) {
        x0 = (int)ui_layout_x(sx);
        x1 = (int)(ui_layout_x(sx + wd) + 0.5f);
    }
    static int last[4] = {-1, -1, -1, -1};
    scissor_box[0] = left, scissor_box[1] = top, scissor_box[2] = wd, scissor_box[3] = ht;
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 > PSP_SCREEN_WIDTH) {
        x1 = PSP_SCREEN_WIDTH;
    }
    if (y1 > PSP_SCREEN_HEIGHT) {
        y1 = PSP_SCREEN_HEIGHT;
    }
    static u32 last_epoch;
    if (last_epoch == psp_gx_state_epoch && last[0] == x0 && last[1] == y0 && last[2] == x1 && last[3] == y1) {
        return;
    }
    last[0] = x0, last[1] = y0, last[2] = x1, last[3] = y1;
    last_epoch = psp_gx_state_epoch;
    psp_gx_flush_batch();
    sceGuScissor(x0, y0, x1 - x0, y1 - y0); /* x, y, width, height: the GE's end is x + width - 1 */
}

/* The field offset only matters on an interlaced display. */
void GXSetViewportJitter(f32 left, f32 top, f32 wd, f32 ht, f32 nearz, f32 farz, u32 field) {
    (void)field;
    GXSetViewport(left, top, wd, ht, nearz, farz);
}

void GXGetViewportv(f32 *vp) {
    memcpy(vp, viewport, sizeof(viewport));
}

/* GX's clip-space depth runs from -w (near) to 0 (far), the GE's from -w to w:
 * the depth row becomes twice itself plus the w row. The GE multiplies row
 * vectors, so its matrix is GX's transposed. */
/* The 3D world's near plane at least this far: the GE's depth buffer has
 * 16 bits to the GameCube's 24, and the game's projections start at 1 (to
 * 21000). A surface d away resolves depth steps of about d * d / (near *
 * 65536): with 1, decals and shadows a fraction of a unit over the ground
 * fought with it a few metres away.
 *
 * Further out helps big triangles too: the GE trims a triangle at the near
 * plane, but drops it whole when a corner then lands more than about 2048
 * pixels from the screen's centre, and the trimmed edge lands at about
 * (sideways distance / near) times the focal length. Twice the near plane
 * keeps triangles twice as wide. What is nearer than it is clipped (the
 * camera stays well behind the player). make PSP_NEAR=n sets it. */
#ifndef PSO_PSP_WORLD_NEAR
#define PSO_PSP_WORLD_NEAR 10
#endif
#define WORLD_NEAR_MIN ((f32)(PSO_PSP_WORLD_NEAR))

/* GX's projection as the GE's: GX clips z to [-w, 0], the GE to [-w, w]. */
static void ge_projection(f32 m[4][4], ScePspFMatrix4 *ge) {
    f32 z[4];
    int i;
    for (i = 0; i < 4; i++) {
        z[i] = 2.0f * m[2][i] + m[3][i];
    }
    ge->x.x = m[0][0], ge->x.y = m[1][0], ge->x.z = z[0], ge->x.w = m[3][0];
    ge->y.x = m[0][1], ge->y.y = m[1][1], ge->y.z = z[1], ge->y.w = m[3][1];
    ge->z.x = m[0][2], ge->z.y = m[1][2], ge->z.z = z[2], ge->z.w = m[3][2];
    ge->w.x = m[0][3], ge->w.y = m[1][3], ge->w.z = z[3], ge->w.w = m[3][3];
}

static ScePspFMatrix4 projection_screen = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
static ScePspFMatrix4 projection_world = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
static int projection_sent = -1; /* 0 screen, 1 world, -1 unknown */
/* The near plane projection_world moved out to, or 0 when it is the game's. */
static f32 world_near;
static u32 projection_epoch;

static void load_projection(f32 m[4][4]) {
    static f32 last[4][4];
    static int last_valid;
    f32 w[4][4];
    /* The game sets the projection before most draws; only a change goes
     * to the GE (and ends the batch). */
    if (last_valid && memcmp(last, m, sizeof(last)) == 0) {
        return;
    }
    memcpy(last, m, sizeof(last));
    last_valid = 1;
    ge_projection(m, &projection_screen);
    memcpy(w, m, sizeof(w));
    world_near = 0.0f;
    if (m[3][2] == -1.0f && m[3][3] == 0.0f && m[2][2] != 0.0f && m[2][2] != 1.0f) {
        /* GX's perspective: m22 = -n / (f - n), m23 = -f n / (f - n) */
        f32 a = m[2][2], b = m[2][3];
        f32 f = b / a, n = -a * f / (1.0f - a);
        if (n > 0.0f && n < WORLD_NEAR_MIN && f > WORLD_NEAR_MIN * 4.0f) {
            n = WORLD_NEAR_MIN;
            world_near = n;
            w[2][2] = -n / (f - n);
            w[2][3] = -f * n / (f - n);
        }
    }
    ge_projection(w, &projection_world);
    projection_sent = -1;
}

/* The 3D world's projection (the GE's layout: column vectors as rows) and
 * the normalised device coordinates the GE takes before it drops a
 * primitive: x0 < x < x1, y0 < y < y1 keep a vertex inside its 4096-pixel
 * space, less a margin. */
const ScePspFMatrix4 *psp_gx_world_projection(f32 limits[4]) {
    const f32 margin = 64.0f;
    f32 hw = ge_viewport[2] * 0.5f, hh = ge_viewport[3] * 0.5f;
    if (hw < 1.0f || hh < 1.0f) {
        return NULL;
    }
    /* screen x = cx + x hw; screen y = cy - y hh */
    limits[0] = (margin - ge_viewport[0]) / hw;
    limits[1] = (4096.0f - margin - ge_viewport[0]) / hw;
    limits[2] = (ge_viewport[1] - (4096.0f - margin)) / hh;
    limits[3] = (ge_viewport[1] - margin) / hh;
    return &projection_world;
}

/* Whether a sphere in view space (GX's camera looks down -z) can be on
 * screen: inside the four side planes of the projection the GE draws the
 * world with, and not wholly behind the camera. For the game's culling
 * (psp_render_tuning.h). */
int psp_gx_sphere_on_screen(const f32 *v, f32 r) {
    const ScePspFMatrix4 *p = &projection_world;
    int i;
    if (v[2] - r > 0.0f) {
        return 0;
    }
    for (i = 0; i < 4; i++) {
        f32 s = (i & 1) ? -1.0f : 1.0f;
        /* rows: w +/- x (left, right), w +/- y (bottom, top) */
        f32 a = p->x.w + s * ((i < 2) ? p->x.x : p->x.y);
        f32 b = p->y.w + s * ((i < 2) ? p->y.x : p->y.y);
        f32 c = p->z.w + s * ((i < 2) ? p->z.x : p->z.y);
        f32 d = p->w.w + s * ((i < 2) ? p->w.x : p->w.y);
        f32 len = __builtin_sqrtf(a * a + b * b + c * c);
        if (a * v[0] + b * v[1] + c * v[2] + d < -r * len) {
            return 0;
        }
    }
    return 1;
}

/* The radius in screen pixels a sphere in view space covers once projected
 * (the larger of its horizontal and vertical extent). */
f32 psp_gx_sphere_pixels(const f32 *v, f32 r) {
    f32 depth = -v[2];
    f32 kx = fabsf(projection_world.x.x) * ge_viewport[2] * 0.5f;
    f32 ky = fabsf(projection_world.y.y) * ge_viewport[3] * 0.5f;
    if (depth <= r) {
        return 4096.0f; /* the camera is inside or at it */
    }
    return r * (kx > ky ? kx : ky) / depth;
}

f32 psp_gx_world_near(void) {
    return world_near;
}

void psp_gx_use_projection(int world) {
    if (projection_sent == world && projection_epoch == psp_gx_state_epoch) {
        return;
    }
    psp_gx_flush_batch();
    sceGuSetMatrix(GU_PROJECTION, world ? &projection_world : &projection_screen);
    projection_sent = world;
    projection_epoch = psp_gx_state_epoch;
}

void GXSetProjection(f32 mtx[4][4], GXProjectionType type) {
    load_projection(mtx);
    projection[0] = (f32)type;
    projection[1] = mtx[0][0];
    projection[3] = mtx[1][1];
    projection[5] = mtx[2][2];
    projection[6] = mtx[2][3];
    if (type == GX_PERSPECTIVE) {
        projection[2] = mtx[0][2];
        projection[4] = mtx[1][2];
    } else {
        projection[2] = mtx[0][3];
        projection[4] = mtx[1][3];
    }
}

void GXGetProjectionv(f32 *p) {
    memcpy(p, projection, sizeof(projection));
}

/* Where a model-space point lands in the viewport (the SDK's GXProject). */
void GXProject(f32 x, f32 y, f32 z, f32 mtx[3][4], f32 *pm, f32 *vp, f32 *sx, f32 *sy, f32 *sz) {
    f32 ex = mtx[0][0] * x + mtx[0][1] * y + mtx[0][2] * z + mtx[0][3];
    f32 ey = mtx[1][0] * x + mtx[1][1] * y + mtx[1][2] * z + mtx[1][3];
    f32 ez = mtx[2][0] * x + mtx[2][1] * y + mtx[2][2] * z + mtx[2][3];
    f32 xc, yc, zc, wc;
    if (pm[0] == (f32)GX_PERSPECTIVE) {
        xc = ex * pm[1] + ez * pm[2];
        yc = ey * pm[3] + ez * pm[4];
        zc = pm[6] + ez * pm[5];
        wc = 1.0f / -ez;
    } else {
        xc = ex * pm[1] + pm[2];
        yc = ey * pm[3] + pm[4];
        zc = ez * pm[5] + pm[6];
        wc = 1.0f;
    }
    *sx = vp[2] / 2.0f + vp[0] + wc * xc * vp[2] / 2.0f;
    *sy = vp[3] / 2.0f + vp[1] - wc * yc * vp[3] / 2.0f;
    *sz = vp[5] + wc * zc * (vp[5] - vp[4]);
}

/* ---------------------------------------------------------------------------
 * Frame buffer copies
 * ------------------------------------------------------------------------- */

f32 GXGetYScaleFactor(u16 efbHeight, u16 xfbHeight) {
    return (f32)xfbHeight / (f32)efbHeight;
}

/* The number of lines the copy writes. */
u32 GXSetDispCopyYScale(f32 vscale) {
    return (u32)(480.0f * vscale);
}

GXTlutRegionCallback GXSetTlutRegionCallback(GXTlutRegionCallback f) {
    GXTlutRegionCallback previous = tlut_region_callback;
    tlut_region_callback = f;
    return previous;
}
