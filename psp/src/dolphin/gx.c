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
int psp_gx_debug_mode;
/* No periodic perf/prof/mem reports while diagnosing: set by a debug mode
 * other than 0 and, for the rest of the session, by the first L+R. */
int psp_gx_reports_quiet;
int psp_gx_dump_armed, psp_gx_dump_pending;
int psp_gx_trace_frame;
static int trace_next;
static void flush_list(const char *why);

/* Draws the list so far, then logs every GE register as the GE left it. */
void psp_gx_dump_ge_state(void) {
    int i;
    psp_gx_dump_pending = 0;
    flush_list("GE state dump");
    OSReport("GE dump (debug mode %d):\n", psp_gx_debug_mode);
    for (i = 0; i < 256; i += 8) {
        OSReport("GE %02x: %06x %06x %06x %06x %06x %06x %06x %06x\n", i, sceGeGetCmd(i) & 0xFFFFFF,
                 sceGeGetCmd(i + 1) & 0xFFFFFF, sceGeGetCmd(i + 2) & 0xFFFFFF, sceGeGetCmd(i + 3) & 0xFFFFFF,
                 sceGeGetCmd(i + 4) & 0xFFFFFF, sceGeGetCmd(i + 5) & 0xFFFFFF, sceGeGetCmd(i + 6) & 0xFFFFFF,
                 sceGeGetCmd(i + 7) & 0xFFFFFF);
    }
}

static void debug_mode_input(void) {
    static const char *const names[7] = {"off", "cache writeback before draws", "palettes as 8888",
                                         "texture flush and rebind before draws", "texture flush before palette loads",
                                         "GE idle before palette loads", "palette load last in the texture setup"};
    static int held, dump_held;
    SceCtrlData ctrl;
    const unsigned combo = PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_SELECT;
    const unsigned dump_combo = PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER;
    int down;
    if (sceCtrlPeekBufferPositive(&ctrl, 1) < 0) {
        return;
    }
    /* L+R alone (with SELECT it cycles the modes instead) */
    down = (ctrl.Buttons & (dump_combo | PSP_CTRL_SELECT | PSP_CTRL_START)) == dump_combo;
    if (down && !dump_held) {
        trace_next = 1;
        psp_gx_dump_armed = 1;
        psp_gx_reports_quiet = 1;
        OSReport("GX: tracing the draws of the next frame, GE dump at the next TLUT %d draw\n", PSP_GX_DUMP_TLUT);
    }
    dump_held = down;
    down = (ctrl.Buttons & combo) == combo;
    if (down && !held) {
        psp_gx_debug_mode = (psp_gx_debug_mode + 1) % 7;
        psp_gx_reports_quiet = 1;
        OSReport("GX debug mode %d: %s\n", psp_gx_debug_mode, names[psp_gx_debug_mode]);
    }
    held = down;
}
/* The vblank count when the last frame was swapped: it shows from the next
 * vblank (swap_buffers). */
static u32 psp_gx_swap_vcount;

/* ---------------------------------------------------------------------------
 * Kicking the GE
 *
 * pspGu tells the GE how far a direct list goes (sceGeListUpdateStallAddr)
 * after every draw and list call: a system call each, ~800 a frame. Here the
 * GE is told only once KICK_BYTES more of the list are ready, and always at
 * the list's end (finish). It only ever runs later than it did, never ahead
 * of the CPU, so what it reads is still there.
 * ------------------------------------------------------------------------- */

#define KICK_BYTES (8u << 10)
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

/* Ends the list and waits until the GE has drawn it. */
static void finish_list(void) {
    kick_force = 1;
    sceGuFinish();
    kick_force = 0;
    sceGuSync(0, 0);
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

void psp_gx_drain(void) {
    finish_list();
    begin_list(); /* the vertex ring keeps its contents: queued draws still read them */
}

/* Draws what the list holds so far and starts it again, within the frame. */
static void flush_list(const char *why) {
    static int reported;
    psp_gx_flush_batch();
    if (reported < 4) {
        OSReport("GX: %s, drawing the list mid-frame\n", why);
        reported++;
    }
    PSP_PROF_PUSH("gx: wait for the GE (list full)");
    finish_list();
    PSP_PROF_POP();
    vertex_used = 0;
    begin_list();
}

void *psp_alloc_block(const char *name, u32 size, u32 align); /* os.c */

/* Called by OSInit before the arena takes the free memory. */
void __GXReserveMemory(void) {
    if (vertex_ring == NULL) {
        vertex_ring = (u8 *)psp_alloc_block("GX vertices", VERTEX_RING_BYTES, 64);
    }
    if (vertex_ring == NULL) {
        OSPanic(__FILE__, __LINE__, "GX: no memory for vertices\n");
    }
}

/* For draws that bring their own vertices (the converted models' GE lists). */
void psp_gx_reserve_list(void) {
    if ((u32)sceGuCheckList() + LIST_HEADROOM > list_size) {
        flush_list("display list full");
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
        flush_list("vertex ring full");
    } else if ((u32)sceGuCheckList() + LIST_HEADROOM > list_size) {
        /* The lists sit in the game's FIFO buffer, right below its heap: a
         * list that ran past its end would write GE commands over the heap. */
        flush_list("display list full");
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
    static u32 last, total, worst, count, draws_total, prims_total;
    u32 now = sceKernelGetSystemTimeLow(), draws, prims;
    psp_gx_draw_stats(&draws, &prims);
    if (last != 0) {
        u32 dt = now - last;
        total += dt;
        worst = dt > worst ? dt : worst;
        draws_total += draws;
        prims_total += prims;
        if (++count == REPORT_FRAMES && psp_gx_reports_quiet) {
            total = worst = count = draws_total = prims_total = 0;
        } else if (count == REPORT_FRAMES) {
            u32 avg = total / count;
            OSReport("perf: %u.%u fps (avg %u.%u ms, worst %u.%u ms), %u draws / %u primitives a frame\n",
                     avg ? 1000000u / avg : 0, avg ? (10000000u / avg) % 10 : 0, avg / 1000, avg / 100 % 10,
                     worst / 1000, worst / 100 % 10, draws_total / count, prims_total / count);
            total = worst = count = draws_total = prims_total = 0;
        }
    }
    last = now;
}

void GXCopyDisp(void *dest, GXBool clear) {
    (void)dest;
    psp_gx_flush_batch();
    if (frames < 5 || frames % 300 == 0) {
        OSReport("GXCopyDisp: frame %u\n", frames);
    }
    frames++;
    frame_report();
#ifdef PSO_PSP_PROFILE
    psp_prof_frame();
#endif
    PSP_PROF_PUSH("gx: wait for the GE (frame end)");
    finish_list();
    PSP_PROF_POP();
    psp_loading_present((void *)(((uaddr)sceGeEdramGetAddr() + frame_buffers[draw_index]) | 0x40000000u), FRAME_STRIDE,
                        PSP_DISPLAY_PIXEL_FORMAT_565);
    PSP_PROF_PUSH("gx: swap buffers");
    swap_buffers();
    PSP_PROF_POP();
    list_index ^= 1;
    vertex_used = 0;
    begin_list();
    if (psp_gx_trace_frame) {
        OSReport("trace: frame end\n");
        psp_gx_trace_frame = 0;
    }
    if (trace_next) {
        trace_next = 0;
        psp_gx_trace_frame = 1;
        OSReport("trace: frame start (debug mode %d)\n", psp_gx_debug_mode);
    }
    debug_mode_input();
    if (frames % 8 == 0) {
        psp_gx_watch_memory();
    }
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

/* ---------------------------------------------------------------------------
 * Self-test (diagnostic): how the GE samples the bound 8-bit texture
 * ------------------------------------------------------------------------- */

typedef struct {
    u16 u, v;
    s16 x, y, z;
} TestVertex;

static u16 rgb565_of_4444(u16 c) {
    u32 r = (c & 15) * 17, g = ((c >> 4) & 15) * 17, b = ((c >> 8) & 15) * 17;
    return (u16)((r >> 3) | (g >> 2) << 5 | (b >> 3) << 11);
}

/* The 8-bit index of texel (x, y) of a swizzled T8 texture (16-byte by
 * 8-row blocks). */
static u8 swizzled_t8(const u8 *image, int width, int x, int y) {
    return image[((y / 8) * (width / 16) + x / 16) * 128 + (y % 8) * 16 + x % 16];
}

void psp_gx_selftest_bound(void) {
    static u16 clut_copy[256] __attribute__((aligned(64)));
    static int counts[16][17]; /* expected index (0-15) x drawn index (0-15, 16 = other) */
    const u8 *image;
    const u16 *clut;
    int width, height, entries, x, y, i, j, w, h;
    TestVertex *v;
    const u16 *fb;
    if (!psp_gx_bound_t8(&image, &width, &height, &clut, &entries) || width > 512 || height > 512) {
        OSReport("selftest: no 8-bit indexed texture bound\n");
        return;
    }
    entries = entries > 256 ? 256 : entries;
    memcpy(clut_copy, clut, (size_t)entries * 2);
    sceKernelDcacheWritebackRange(clut_copy, sizeof(clut_copy));
    w = width < 480 ? width : 480;
    h = height < 272 ? height : 272;
    flush_list("self-test");
    sceGuDrawBufferList(GU_PSM_5650, (void *)DIALOG_BACKDROP_OFFSET, FRAME_STRIDE);
    sceGuScissor(0, 0, PSP_SCREEN_WIDTH, PSP_SCREEN_HEIGHT);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_ALPHA_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_FOG);
    sceGuDisable(GU_LIGHTING);
    sceGuDisable(GU_COLOR_TEST);
    sceGuDisable(GU_DITHER);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuClutMode(GU_PSM_4444, 0, 0xFF, 0);
    sceGuClutLoad((entries * 2 + 31) / 32, clut_copy);
    sceGuTexMode(GU_PSM_T8, 0, 0, 1);
    sceGuTexImage(0, width, height, width, image);
    sceGuTexFlush();
    v = (TestVertex *)sceGuGetMemory(2 * sizeof(TestVertex));
    v[0].u = 0, v[0].v = 0, v[0].x = 0, v[0].y = 0, v[0].z = 0;
    v[1].u = (u16)w, v[1].v = (u16)h, v[1].x = (s16)w, v[1].y = (s16)h, v[1].z = 0;
    sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, NULL, v);
    finish_list();
    fb = (const u16 *)((uaddr)vram(DIALOG_BACKDROP_OFFSET) | 0x40000000u);
    memset(counts, 0, sizeof(counts));
    for (y = 0; y < h; y += 3) {
        for (x = 0; x < w; x += 3) {
            u8 want = swizzled_t8(image, width, x, y);
            u16 got = fb[y * FRAME_STRIDE + x];
            int match = 16;
            if (rgb565_of_4444(clut_copy[want]) == got) {
                match = want < 16 ? want : 16;
            } else {
                for (j = 0; j < 16 && j < entries; j++) {
                    if (rgb565_of_4444(clut_copy[j]) == got) {
                        match = j;
                        break;
                    }
                }
            }
            if (want < 16) {
                counts[want][match]++;
            }
        }
    }
    OSReport("selftest: texture %p %dx%d, palette %p (%d entries)\n", image, width, height, clut, entries);
    for (i = 0; i < 16; i++) {
        int total = 0;
        for (j = 0; j < 17; j++) {
            total += counts[i][j];
        }
        if (total == 0) {
            continue;
        }
        OSReport("selftest: index %2d (%4d texels) drawn as: 0:%d 1:%d 2:%d 3:%d 4:%d 5:%d 6:%d 7:%d 8+:%d other:%d\n", i,
                 total, counts[i][0], counts[i][1], counts[i][2], counts[i][3], counts[i][4], counts[i][5], counts[i][6],
                 counts[i][7],
                 counts[i][8] + counts[i][9] + counts[i][10] + counts[i][11] + counts[i][12] + counts[i][13] +
                     counts[i][14] + counts[i][15],
                 counts[i][16]);
    }
    vertex_used = 0;
    begin_list();
    GXInvalidateTexAll(); /* the test bound its own texture and palette */
}

void psp_gx_replay_test(const void *vertices, int count, int prim, int vtype) {
    static const char *const names[5] = {"as drawn", "+ texture cache flush", "+ palette reloaded from the game's address",
                                         "+ palette reloaded from a fresh copy", "+ nearest, blending off, REPLACE"};
    static u16 fresh[256] __attribute__((aligned(64)));
    const void *game_clut = (const void *)((sceGeGetCmd(0xB0) & 0xFFFFFF) | ((sceGeGetCmd(0xB1) & 0x0F0000) << 8));
    int game_blocks = (int)(sceGeGetCmd(0xC4) & 0x3F);
    int variant;
    memcpy(fresh, (const void *)((uaddr)game_clut | 0x40000000u), sizeof(fresh)); /* RAM as the GE sees it */
    OSReport("replay: game palette %p, %d blocks; in RAM: %04x %04x %04x %04x %04x %04x\n", game_clut, game_blocks,
             fresh[0], fresh[1], fresh[2], fresh[3], fresh[4], fresh[5]);
    memcpy(fresh, game_clut, sizeof(fresh)); /* as the CPU sees it */
    sceKernelDcacheWritebackRange(fresh, sizeof(fresh));
    for (variant = 0; variant < 5; variant++) {
        const u16 *fb = (const u16 *)((uaddr)vram(DIALOG_BACKDROP_OFFSET) | 0x40000000u);
        u16 colour[12];
        int hits[12], kinds = 0, other = 0, x0 = 999, x1 = -1, y0 = 999, y1 = -1, x, y, i;
        sceGuDrawBufferList(GU_PSM_5650, (void *)DIALOG_BACKDROP_OFFSET, FRAME_STRIDE);
        sceGuClearColor(0);
        sceGuClear(GU_COLOR_BUFFER_BIT);
        if (variant == 1) {
            sceGuTexFlush();
        } else if (variant == 2) {
            sceGuClutLoad(game_blocks, game_clut);
        } else if (variant == 3) {
            sceGuClutLoad(game_blocks, fresh);
        } else if (variant == 4) {
            sceGuTexFilter(GU_NEAREST, GU_NEAREST);
            sceGuDisable(GU_BLEND);
            sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
        }
        sceGuDrawArray(prim, vtype, count, NULL, vertices);
        finish_list();
        for (y = 0; y < PSP_SCREEN_HEIGHT; y++) {
            for (x = 0; x < PSP_SCREEN_WIDTH; x++) {
                u16 c = fb[y * FRAME_STRIDE + x];
                if (c == 0) {
                    continue;
                }
                x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1;
                y0 = y < y0 ? y : y0, y1 = y > y1 ? y : y1;
                for (i = 0; i < kinds && colour[i] != c; i++) {
                }
                if (i < kinds) {
                    hits[i]++;
                } else if (kinds < 12) {
                    colour[kinds] = c;
                    hits[kinds++] = 1;
                } else {
                    other++;
                }
            }
        }
        OSReport("replay %d (%s): pixels in %d..%d x %d..%d, %d colours\n", variant, names[variant], x0, x1, y0, y1, kinds);
        for (i = 0; i < kinds; i++) {
            u16 c = colour[i];
            if (hits[i] >= 4) {
                OSReport("replay %d:   rgb %02x%02x%02x x %d\n", variant, (c & 31) << 3, ((c >> 5) & 63) << 2,
                         ((c >> 11) & 31) << 3, hits[i]);
            }
        }
        if (other) {
            OSReport("replay %d:   other colours x %d\n", variant, other);
        }
        vertex_used = 0;
        begin_list();
    }
    GXInvalidateTexAll();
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

static void send_viewport(void) {
    f32 left = viewport[0] - (f32)scissor_offset[0], top = viewport[1] - (f32)scissor_offset[1];
    f32 wd = viewport[2], ht = viewport[3];
    int centre_x = ui_offset_view() ? (int)ui_layout_x(left + wd / 2) : (int)((left + wd / 2) * PSP_SCALE_X);
    sceGuViewport(2048 - PSP_SCREEN_WIDTH / 2 + centre_x,
                  2048 - PSP_SCREEN_HEIGHT / 2 + (int)((top + ht / 2) * PSP_SCALE_Y), (int)(wd * PSP_SCALE_X),
                  (int)(ht * PSP_SCALE_Y));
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
static void load_projection(f32 m[4][4]) {
    static f32 last[4][4];
    static u32 last_epoch;
    static int last_valid;
    ScePspFMatrix4 ge;
    f32 z[4];
    int i;
    /* The game sets the projection before most draws; only a change goes
     * to the GE (and ends the batch). */
    if (last_valid && last_epoch == psp_gx_state_epoch && memcmp(last, m, sizeof(last)) == 0) {
        return;
    }
    memcpy(last, m, sizeof(last));
    last_valid = 1;
    last_epoch = psp_gx_state_epoch;
    psp_gx_flush_batch();
    for (i = 0; i < 4; i++) {
        z[i] = 2.0f * m[2][i] + m[3][i];
    }
    ge.x.x = m[0][0], ge.x.y = m[1][0], ge.x.z = z[0], ge.x.w = m[3][0];
    ge.y.x = m[0][1], ge.y.y = m[1][1], ge.y.z = z[1], ge.y.w = m[3][1];
    ge.z.x = m[0][2], ge.z.y = m[1][2], ge.z.z = z[2], ge.z.w = m[3][2];
    ge.w.x = m[0][3], ge.w.y = m[1][3], ge.w.z = z[3], ge.w.w = m[3][3];
    sceGuSetMatrix(GU_PROJECTION, &ge);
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
