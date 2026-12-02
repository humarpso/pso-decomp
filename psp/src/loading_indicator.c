/* A spinner while the screen stays black during loading.
 *
 * The game loads many files with plain synchronous reads (GameCube discs
 * answer in milliseconds; a memory stick, an ISO driver or PSPLink's USB do
 * not), and often shows only a black screen meanwhile. A thread of its own
 * looks at the frame on display every STEP_US; once it has been black for
 * DELAY_US, it draws a ring of dots into it with the CPU. A frame with
 * anything on it (the game's own "Now Loading", a fade, a dialog) gets no
 * spinner, and a new black frame gets it back within a step, so it does not
 * blink. The GE only draws into the other buffer, so they never meet. */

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

static SceUID thread = -1;

/* x, y of each dot (a circle of RADIUS, from 12 o'clock clockwise). */
static const signed char dot_offset[DOTS][2] = {
    {0, -11}, {8, -8}, {11, 0}, {8, 8}, {0, 11}, {-8, 8}, {-11, 0}, {-8, -8},
};

static void fill_size(void *top, int stride, int format, int x, int y, int size, unsigned int rgb) {
    int i, j;
    if (format == PSP_DISPLAY_PIXEL_FORMAT_8888) {
        unsigned int *p = (unsigned int *)top;
        unsigned int c = 0xFF000000u | rgb;
        for (j = 0; j < size; j++) {
            for (i = 0; i < size; i++) {
                p[(y + j) * stride + x + i] = c;
            }
        }
    } else { /* 5650 */
        unsigned short *p = (unsigned short *)top;
        unsigned short c = (unsigned short)(((rgb >> 3) & 0x1F) | (((rgb >> 10) & 0x3F) << 5) | (((rgb >> 19) & 0x1F) << 11));
        for (j = 0; j < size; j++) {
            for (i = 0; i < size; i++) {
                p[(y + j) * stride + x + i] = c;
            }
        }
    }
}

static void fill(void *top, int stride, int format, int x, int y, unsigned int rgb) {
    fill_size(top, stride, format, x, y, DOT, rgb);
}

#ifdef PSO_PSP_TRACE
/* Traced builds: the latest function, its call site and the entry count, in
 * hex at the top left, so a hang that silences the USB log still shows where
 * the game is (and, by the count moving or not, whether it runs at all). */
void psp_trace_state(unsigned int *fn, unsigned int *site, unsigned int *count);

/* 3x5 hex digits, rows top to bottom, 3 bits each (left = 4). */
static const unsigned short hex_font[16] = {
    075557, 026227, 071747, 071717, 055711, 074717, 074757, 071111,
    075757, 075717, 075755, 065656, 074447, 065556, 074647, 074644,
};

static void draw_hex(void *top, int stride, int format, int x, int y, unsigned int v) {
    int d, row, col;
    for (d = 0; d < 8; d++) {
        unsigned int glyph = hex_font[(v >> (28 - 4 * d)) & 15];
        for (row = 0; row < 7; row++) {
            for (col = 0; col < 4; col++) {
                int on = row > 0 && row < 6 && col < 3 && ((glyph >> ((5 - row) * 3 + (2 - col))) & 1);
                fill_size(top, stride, format, x + d * 8 + col * 2, y + row * 2, 2, on ? 0xFFFFFF : 0x000000);
            }
        }
    }
}
#endif

/* The frame on display, uncached (straight from VRAM), or NULL. */
static void *displayed(int *stride, int *format) {
    void *top;
    if (sceDisplayGetFrameBuf(&top, stride, format, PSP_DISPLAY_SETBUF_NEXTFRAME) < 0 || top == NULL ||
        (*format != PSP_DISPLAY_PIXEL_FORMAT_565 && *format != PSP_DISPLAY_PIXEL_FORMAT_8888)) {
        return NULL;
    }
    return (void *)((unsigned int)top | 0x40000000u);
}

/* Whether a grid of pixels over the frame is all black, away from where the
 * spinner (and in traced builds the numbers) are drawn. */
static int is_black(const void *top, int stride, int format) {
    int x, y;
    for (y = 40; y < 224; y += 12) {
        for (x = 16; x < 420; x += 12) {
            unsigned int r, g, b;
            if (format == PSP_DISPLAY_PIXEL_FORMAT_8888) {
                unsigned int c = ((const unsigned int *)top)[y * stride + x];
                r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;
            } else { /* 5650: to 8 bits a channel */
                unsigned int c = ((const unsigned short *)top)[y * stride + x];
                r = (c & 0x1F) << 3, g = ((c >> 5) & 0x3F) << 2, b = ((c >> 11) & 0x1F) << 3;
            }
            if (r > 8 || g > 8 || b > 8) {
                return 0;
            }
        }
    }
    return 1;
}

static void draw(void *top, int stride, int format, int frame) {
    int k;
    for (k = 0; k < DOTS; k++) {
        int age = (frame - k + DOTS) % DOTS; /* 0: the lit dot, then fading behind it */
        unsigned int level = age == 0 ? 0xFF : age == 1 ? 0xA0 : age == 2 ? 0x60 : 0x30;
        fill(top, stride, format, CENTRE_X + dot_offset[k][0] - DOT / 2, CENTRE_Y + dot_offset[k][1] - DOT / 2,
             level | level << 8 | level << 16);
    }
#ifdef PSO_PSP_TRACE
    {
        unsigned int fn, site, count;
        psp_trace_state(&fn, &site, &count);
        draw_hex(top, stride, format, 8, 8, fn);
        draw_hex(top, stride, format, 80, 8, site);
        draw_hex(top, stride, format, 152, 8, count);
    }
#endif
}

static int run(SceSize args, void *argp) {
    int frame = 0, stride, format;
    unsigned int black_since = 0;
    (void)args;
    (void)argp;
    for (;;) {
        void *top;
        sceKernelDelayThread(STEP_US);
        top = displayed(&stride, &format);
        if (top == NULL || !is_black(top, stride, format)) {
            black_since = 0;
            continue;
        }
        if (black_since == 0) {
            black_since = sceKernelGetSystemTimeLow() | 1;
        } else if (sceKernelGetSystemTimeLow() - black_since > DELAY_US) {
            draw(top, stride, format, frame++);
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

/* The thread starts with the first frame or read; the screen decides the rest. */
void psp_loading_begin(void) {
    start_thread();
}

void psp_loading_frame(void) {
    start_thread();
}

void psp_loading_end(void) {}
