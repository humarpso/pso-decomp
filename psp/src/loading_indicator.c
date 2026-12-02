/* A spinner while the game waits on a synchronous disc read.
 *
 * The game loads many files with plain synchronous reads (GameCube discs
 * answer in milliseconds; a memory stick, an ISO driver or PSPLink's USB do
 * not), and draws nothing meanwhile: the screen stays black. While such a
 * read is under way (psp_loading_begin .. psp_loading_end), or no frame has
 * been shown (psp_loading_frame, from GXCopyDisp) for more than DELAY_US, a
 * thread of its own draws a ring of dots with the CPU into the frame the
 * display shows. The GE only draws into the other buffer, so they never
 * meet; the game's next frame replaces the spinner. */

#include <pspdisplay.h>
#include <pspkernel.h>

#include "psp_loading.h"

#define DELAY_US 300000
#define STEP_US 90000
#define DOTS 8
#define DOT 4
#define CENTRE_X 452
#define CENTRE_Y 244
#define RADIUS 11

static volatile int busy;              /* nesting depth */
static volatile unsigned int busy_since; /* sceKernelGetSystemTimeLow at the outermost begin */
static volatile unsigned int last_frame; /* when the game last showed a frame */
static SceUID thread = -1;

/* x, y of each dot (a circle of RADIUS, from 12 o'clock clockwise). */
static const signed char dot_offset[DOTS][2] = {
    {0, -11}, {8, -8}, {11, 0}, {8, 8}, {0, 11}, {-8, 8}, {-11, 0}, {-8, -8},
};

static void fill(void *top, int stride, int format, int x, int y, unsigned int rgb) {
    int i, j;
    if (format == PSP_DISPLAY_PIXEL_FORMAT_8888) {
        unsigned int *p = (unsigned int *)top;
        unsigned int c = 0xFF000000u | rgb;
        for (j = 0; j < DOT; j++) {
            for (i = 0; i < DOT; i++) {
                p[(y + j) * stride + x + i] = c;
            }
        }
    } else { /* 5650 */
        unsigned short *p = (unsigned short *)top;
        unsigned short c = (unsigned short)(((rgb >> 3) & 0x1F) | (((rgb >> 10) & 0x3F) << 5) | (((rgb >> 19) & 0x1F) << 11));
        for (j = 0; j < DOT; j++) {
            for (i = 0; i < DOT; i++) {
                p[(y + j) * stride + x + i] = c;
            }
        }
    }
}

static void draw(int frame) {
    void *top;
    int stride, format, k;
    if (sceDisplayGetFrameBuf(&top, &stride, &format, PSP_DISPLAY_SETBUF_NEXTFRAME) < 0 || top == NULL ||
        (format != PSP_DISPLAY_PIXEL_FORMAT_565 && format != PSP_DISPLAY_PIXEL_FORMAT_8888)) {
        return;
    }
    top = (void *)((unsigned int)top | 0x40000000u); /* uncached: straight to VRAM */
    for (k = 0; k < DOTS; k++) {
        int age = (frame - k + DOTS) % DOTS; /* 0: the lit dot, then fading behind it */
        unsigned int level = age == 0 ? 0xFF : age == 1 ? 0xA0 : age == 2 ? 0x60 : 0x30;
        fill(top, stride, format, CENTRE_X + dot_offset[k][0] - DOT / 2, CENTRE_Y + dot_offset[k][1] - DOT / 2,
             level | level << 8 | level << 16);
    }
}

static int run(SceSize args, void *argp) {
    int frame = 0;
    (void)args;
    (void)argp;
    for (;;) {
        sceKernelDelayThread(STEP_US);
        unsigned int now = sceKernelGetSystemTimeLow();
        if ((busy > 0 && now - busy_since > DELAY_US) || (last_frame != 0 && now - last_frame > DELAY_US)) {
            draw(frame++);
        }
    }
    return 0;
}

static void start_thread(void) {
    if (thread < 0) {
        /* Above the game's threads, to draw while they wait on the disc. */
        thread = sceKernelCreateThread("loading spinner", run, 0x16, 0x1000, PSP_THREAD_ATTR_USER, NULL);
        if (thread >= 0) {
            sceKernelStartThread(thread, 0, NULL);
        }
    }
}

void psp_loading_begin(void) {
    if (busy++ == 0) {
        busy_since = sceKernelGetSystemTimeLow();
    }
    start_thread();
}

void psp_loading_frame(void) {
    last_frame = sceKernelGetSystemTimeLow();
    start_thread();
}

void psp_loading_end(void) {
    if (busy > 0) {
        busy--;
    }
}
