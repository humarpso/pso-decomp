/* Dolphin SDK GX on the PSP, drawn with the GE through pspGu: the display
 * set-up, the frame (GXCopyDisp ends one), the transform state the game sets
 * and reads back, and the calculations GX does on the CPU. Lighting and the
 * other render state are in gx_state.c.
 *
 * The display: two 16-bit (565) colour buffers and a 16-bit depth buffer in
 * VRAM, 820 KB, which leaves the rest of the 2 MB for textures. The GE's
 * display lists live in the FIFO buffer the game gives GXInit (on the
 * GameCube, GX's command FIFO), split in two: one is built while the other
 * draws, so they cost no memory of their own.
 *
 * The game draws in the GameCube's 640x480 frame; the viewport and scissor
 * scale it to the PSP's 480x272 (stretched to the full screen). */

#include <string.h>

#include <pspdisplay.h>
#include <pspgu.h>
#include <pspkernel.h>

#include <dolphin/gx.h>
#include <dolphin/os.h>

#include "gx_internal.h"

#define FRAME_STRIDE 512
#define FRAME_BYTES (FRAME_STRIDE * PSP_SCREEN_HEIGHT * 2)

static GXFifoObj fifo;
static u32 *lists[2];
static u32 list_size;
static int list_index;
static u32 clear_color;
static u32 clear_depth;

static void begin_list(void) {
    sceGuStart(GU_DIRECT, lists[list_index]);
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

    sceGuInit();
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
    sceGuClearColor(0);
    sceGuClearDepth(65535);
    sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
    sceGuFinish();
    sceGuSync(0, 0);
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
void GXCopyDisp(void *dest, GXBool clear) {
    (void)dest;
    sceGuFinish();
    sceGuSync(0, 0);
    sceGuSwapBuffers();
    list_index ^= 1;
    begin_list();
    if (clear) {
        sceGuClearColor(clear_color);
        sceGuClearDepth(clear_depth);
        sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
    }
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

void GXSetViewport(f32 left, f32 top, f32 wd, f32 ht, f32 nearz, f32 farz) {
    viewport[0] = left;
    viewport[1] = top;
    viewport[2] = wd;
    viewport[3] = ht;
    viewport[4] = nearz;
    viewport[5] = farz;
    /* Centre and size in the PSP's frame (the GE's screen is centred on 2048). */
    sceGuViewport(2048 - PSP_SCREEN_WIDTH / 2 + (int)((left + wd / 2) * PSP_SCALE_X),
                  2048 - PSP_SCREEN_HEIGHT / 2 + (int)((top + ht / 2) * PSP_SCALE_Y), (int)(wd * PSP_SCALE_X),
                  (int)(ht * PSP_SCALE_Y));
    sceGuDepthRange((int)(nearz * 65535.0f), (int)(farz * 65535.0f));
}

void GXSetScissor(u32 left, u32 top, u32 wd, u32 ht) {
    int x0 = (int)(left * PSP_SCALE_X), y0 = (int)(top * PSP_SCALE_Y);
    int x1 = (int)((left + wd) * PSP_SCALE_X + 0.5f), y1 = (int)((top + ht) * PSP_SCALE_Y + 0.5f);
    sceGuScissor(x0, y0, x1, y1);
}

/* The field offset only matters on an interlaced display. */
void GXSetViewportJitter(f32 left, f32 top, f32 wd, f32 ht, f32 nearz, f32 farz, u32 field) {
    (void)field;
    GXSetViewport(left, top, wd, ht, nearz, farz);
}

void GXGetViewportv(f32 *vp) {
    memcpy(vp, viewport, sizeof(viewport));
}

void GXSetProjection(f32 mtx[4][4], GXProjectionType type) {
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

/* ---------------------------------------------------------------------------
 * Textures
 * ------------------------------------------------------------------------- */

/* The bytes a texture takes in GX's tiled layout: 32-byte tiles of 8x8 texels
 * (4-bit formats), 8x4 (8-bit) or 4x4 (16-bit), and 4x4 tiles of 64 bytes
 * for RGBA8. With mipmaps, every level down to max_lod. */
u32 GXGetTexBufferSize(u16 width, u16 height, u32 format, GXBool mipmap, u8 max_lod) {
    u32 shift_w, shift_h, tile_bytes = 32, size = 0, levels, i;
    u32 w = width, h = height;
    switch (format) {
    case GX_TF_I4:
    case GX_TF_C4:
    case GX_TF_CMPR:
        shift_w = 3;
        shift_h = 3;
        break;
    case GX_TF_I8:
    case GX_TF_IA4:
    case GX_TF_C8:
        shift_w = 3;
        shift_h = 2;
        break;
    case GX_TF_RGBA8:
        shift_w = 2;
        shift_h = 2;
        tile_bytes = 64;
        break;
    default:
        shift_w = 2;
        shift_h = 2;
        break;
    }
    levels = mipmap ? max_lod : 1;
    for (i = 0; i < levels; i++) {
        size += ((w + (1u << shift_w) - 1) >> shift_w) * ((h + (1u << shift_h) - 1) >> shift_h) * tile_bytes;
        if (w == 1 && h == 1) {
            break;
        }
        w = w > 1 ? w >> 1 : 1;
        h = h > 1 ? h >> 1 : 1;
    }
    return size;
}

GXTlutRegionCallback GXSetTlutRegionCallback(GXTlutRegionCallback f) {
    GXTlutRegionCallback previous = tlut_region_callback;
    tlut_region_callback = f;
    return previous;
}
