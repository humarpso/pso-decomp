/* The game's NOW LOADING picture (or, without it, a spinner) while the
 * screen stays black during loading.
 *
 * The game loads many files with plain synchronous reads (GameCube discs
 * answer in milliseconds; a memory stick, an ISO driver or PSPLink's USB do
 * not), and often shows only a black screen meanwhile. A thread of its own
 * looks at the frame on display every STEP_US; once it has been black for
 * DELAY_US, it draws into it with the CPU: the picture and turning compass
 * the game shows when it loads (PSP_LOADING.BIN, made from NowLoading.prs by
 * psp_resources' generated.py, at the screen's size), or a ring of dots
 * when that file cannot be read. A frame with
 * anything on it (the game's own "Now Loading", a fade, a dialog) gets no
 * spinner, and a new black frame gets it back within a step, so it does not
 * blink. The GE only draws into the other buffer, so they never meet. */

#include <math.h>
#include <malloc.h>
#include <pspdisplay.h>
#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <pspsdk.h>
#include <stddef.h>
#include <string.h>

#include "psp_loading.h"

#define DELAY_US 300000
#define STEP_US 90000
#define PICTURE_STEP_US 40000 /* how often the compass turns while it shows */
#define DOTS 8
#define DOT 4
#define CENTRE_X 452
#define CENTRE_Y 244
#define RADIUS 11

static SceUID thread = -1;
/* Set while the thread draws over a black screen: the frames the game
 * finishes meanwhile get the picture before they show (psp_loading_present),
 * or each new black frame would blink until the thread's next pass. */
static volatile int showing;
static volatile int shown_frame;

void psp_dvd_path(const char *name, char *out, size_t size); /* dolphin/dvd.c */

/* PSP_LOADING.BIN (generated.py has the layout). */
typedef struct {
    char magic[4];
    unsigned short version, compass_size;
    short x, y, width, height;
    float compass_x, compass_y, scale;
} PictureHeader;

static PictureHeader picture;
static unsigned int *picture_pixels; /* 0x00BBGGRR over black */
void psp_umd_log(const char *format, ...);
static unsigned int *compass_pixels; /* 0xAABBGGRR, colour times alpha */
static int picture_tried;

static void load_picture(void) {
    char path[256];
    SceUID fd;
    unsigned int bytes;
    unsigned char *data;
    picture_tried = 1;
    psp_dvd_path("PSP_LOADING.BIN", path, sizeof(path));
    fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    psp_umd_log("loading picture %s: 0x%08x", path, (unsigned)fd);
    if (fd < 0) {
        return;
    }
    if (sceIoRead(fd, &picture, sizeof(picture)) != (int)sizeof(picture) || memcmp(picture.magic, "PNLD", 4) != 0 ||
        picture.version != 1 || picture.width <= 0 || picture.height <= 0 || picture.x < 0 || picture.y < 0 ||
        picture.x + picture.width > 480 || picture.y + picture.height > 272 || picture.compass_size == 0 ||
        picture.compass_size > 128) {
        psp_umd_log("loading picture: bad header");
        sceIoClose(fd);
        return;
    }
    bytes = ((unsigned)picture.width * picture.height + (unsigned)picture.compass_size * picture.compass_size) * 4;
    data = (unsigned char *)malloc(bytes);
    if (data != NULL && sceIoRead(fd, data, bytes) == (int)bytes) {
        picture_pixels = (unsigned int *)data;
        compass_pixels = picture_pixels + picture.width * picture.height;
    } else {
        free(data);
    }
    sceIoClose(fd);
}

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

/* 3x5 hex digits, rows top to bottom, 3 bits each (left = 4). */
static const unsigned short hex_font[16] = {
    075557, 026227, 071747, 071717, 055711, 074717, 074757, 071111,
    075757, 075717, 075755, 065656, 074447, 065556, 074647, 074644,
};

/* Letters and the few marks a path has, in the same 3x5 form. */
static const unsigned short letter_font[26] = {
    025755, 065656, 074447, 065556, 074647, 074644, 074557, 055755, 072227, 011157, 055655, 044447, 057755,
    075555, 075557, 075744, 075571, 075765, 074717, 072222, 055557, 055552, 055775, 055255, 055222, 071247,
};

static unsigned int glyph_of(char c) {
    if (c >= '0' && c <= '9') {
        return hex_font[c - '0'];
    }
    if (c >= 'a' && c <= 'z') {
        c = (char)(c - 'a' + 'A');
    }
    if (c >= 'A' && c <= 'Z') {
        return letter_font[c - 'A'];
    }
    switch (c) {
    case '.':
        return 000002;
    case '/':
        return 011244;
    case '_':
        return 000007;
    case ':':
        return 002020;
    case '-':
        return 000700;
    case ' ':
        return 0;
    default:
        return 0;
    }
}

/* One 3x5 glyph at twice its size on a black cell 8 by 14 pixels. */
static void draw_glyph(void *top, int stride, int format, int x, int y, unsigned int glyph) {
    int row, col;
    for (row = 0; row < 7; row++) {
        for (col = 0; col < 4; col++) {
            int on = row > 0 && row < 6 && col < 3 && ((glyph >> ((5 - row) * 3 + (2 - col))) & 1);
            fill_size(top, stride, format, x + col * 2, y + row * 2, 2, on ? 0xFFFFFF : 0x000000);
        }
    }
}

static void draw_hex(void *top, int stride, int format, int x, int y, unsigned int v) {
    int d;
    for (d = 0; d < 8; d++) {
        draw_glyph(top, stride, format, x + d * 8, y, hex_font[(v >> (28 - 4 * d)) & 15]);
    }
}

/* The last `max` characters of s. */
static void draw_text(void *top, int stride, int format, int x, int y, const char *s, int max) {
    int n = (int)strlen(s), i;
    if (n > max) {
        s += n - max;
    }
    for (i = 0; s[i] != '\0' && i < max; i++) {
        draw_glyph(top, stride, format, x + i * 8, y, glyph_of(s[i]));
    }
}

/* The frame rate at the top right, toggled with SELECT (psp_fps_toggle):
 * the average over the last FPS_FRAMES frames, as "29.9 FPS". */
#define FPS_FRAMES 30
static int fps_shown;
static unsigned int fps_tenths;

void psp_fps_toggle(void) {
    fps_shown = !fps_shown;
}

/* Called once a frame with the finished frame (uncached VRAM). */
void psp_fps_draw(void *top, int stride, int format) {
    static unsigned int last, total, count;
    unsigned int now = sceKernelGetSystemTimeLow();
    char text[12];
    if (last != 0) {
        total += now - last;
        if (++count == FPS_FRAMES) {
            fps_tenths = total ? (unsigned int)(10000000ull * FPS_FRAMES / total) : 0;
            total = count = 0;
        }
    }
    last = now;
    if (!fps_shown || fps_tenths == 0) {
        return;
    }
    snprintf(text, sizeof(text), "%u.%u FPS", fps_tenths / 10, fps_tenths % 10);
    draw_text(top, stride, format, 480 - 4 - (int)strlen(text) * 8, 4, text, 11);
}

#ifdef PSO_PSP_TRACE
/* Traced builds: the latest function, its call site and the entry count, in
 * hex at the top left, so a hang that silences the USB log still shows where
 * the game is (and, by the count moving or not, whether it runs at all). */
void psp_trace_state(unsigned int *fn, unsigned int *site, unsigned int *count);

extern char psp_dvd_last_path[]; /* dolphin/dvd.c */
extern int psp_dvd_last_result;
extern int psp_dvd_open_count;

/* At the bottom left, under what the black-screen test looks at and left
 * of the loading picture: the latest function, its call site and the entry
 * count (still moving or not); the last file opened; its open result. */
static void draw_trace_overlay(void *top, int stride, int format) {
    unsigned int fn, site, count;
    psp_trace_state(&fn, &site, &count);
    draw_hex(top, stride, format, 4, 216, fn);
    draw_hex(top, stride, format, 76, 216, site);
    draw_hex(top, stride, format, 148, 216, count);
    draw_text(top, stride, format, 4, 232, psp_dvd_last_path, 38);
    draw_hex(top, stride, format, 4, 248, (unsigned int)psp_dvd_last_result);
    draw_hex(top, stride, format, 76, 248, (unsigned int)psp_dvd_open_count);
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
    for (y = 40; y < 196; y += 12) { /* above the picture (y 199 on) */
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

static void put(void *top, int stride, int format, int x, int y, unsigned int r, unsigned int g, unsigned int b) {
    if (format == PSP_DISPLAY_PIXEL_FORMAT_8888) {
        ((unsigned int *)top)[y * stride + x] = 0xFF000000u | r | g << 8 | b << 16;
    } else {
        ((unsigned short *)top)[y * stride + x] = (unsigned short)((r >> 3) | (g >> 2) << 5 | (b >> 3) << 11);
    }
}

/* The picture, with the compass added over it turned by `angle` (radians)
 * and pulsing as the game's does (draw_loading_compass). The whole picture
 * is written each time, so the compass never smears. */
static void draw_picture(void *top, int stride, int format, float angle) {
    float c = cosf(angle), s = sinf(angle), pulse = 0.5f + (1.0f + c) / 4.0f;
    float inv = 1.0f / picture.scale, half = picture.compass_size * 0.5f;
    int n = picture.compass_size, x, y;
    /* the compass, rotated, fits in a square of its diagonal */
    float reach = half * 1.415f * picture.scale;
    for (y = 0; y < picture.height; y++) {
        int sy = picture.y + y;
        float dy = sy + 0.5f - picture.compass_y;
        for (x = 0; x < picture.width; x++) {
            int sx = picture.x + x;
            unsigned int p = picture_pixels[y * picture.width + x];
            unsigned int r = p & 0xFF, g = (p >> 8) & 0xFF, b = (p >> 16) & 0xFF;
            float dx = sx + 0.5f - picture.compass_x;
            if (dx > -reach && dx < reach && dy > -reach && dy < reach) {
                /* layout units, turned back into the compass texture */
                float lx = dx * inv, ly = dy * inv;
                int u = (int)(c * lx + s * ly + half), v = (int)(-s * lx + c * ly + half);
                if (u >= 0 && u < n && v >= 0 && v < n) {
                    unsigned int q = compass_pixels[v * n + u];
                    r += (unsigned int)((q & 0xFF) * pulse);
                    g += (unsigned int)(((q >> 8) & 0xFF) * pulse);
                    b += (unsigned int)(((q >> 16) & 0xFF) * pulse);
                    r = r > 255 ? 255 : r, g = g > 255 ? 255 : g, b = b > 255 ? 255 : b;
                }
            }
            put(top, stride, format, sx, sy, r, g, b);
        }
    }
}

static void draw(void *top, int stride, int format, int frame) {
    int k;
    if (picture_pixels != NULL) {
        /* the game turns it 2 degrees a frame at 60 frames a second */
        draw_picture(top, stride, format, (float)frame * (PICTURE_STEP_US / 16667.0f) * 2.0f * 3.14159265f / 180.0f);
        goto overlay;
    }
    for (k = 0; k < DOTS; k++) {
        int age = (frame - k + DOTS) % DOTS; /* 0: the lit dot, then fading behind it */
        unsigned int level = age == 0 ? 0xFF : age == 1 ? 0xA0 : age == 2 ? 0x60 : 0x30;
        fill(top, stride, format, CENTRE_X + dot_offset[k][0] - DOT / 2, CENTRE_Y + dot_offset[k][1] - DOT / 2,
             level | level << 8 | level << 16);
    }
overlay:;
}

static int run(SceSize args, void *argp) {
    int frame = 0, stride, format;
    unsigned int black_since = 0;
    int drawing = 0;
    (void)args;
    (void)argp;
    pspSdkDisableFPUExceptions();
    for (;;) {
        void *top;
        if (!picture_tried) {
            load_picture();
        }
        sceKernelDelayThread(drawing && picture_pixels != NULL ? PICTURE_STEP_US : STEP_US);
        drawing = 0;
        top = displayed(&stride, &format);
#ifdef PSO_PSP_TRACE
        if (top != NULL) {
            draw_trace_overlay(top, stride, format); /* on every frame, black or not */
        }
#endif
        if (top == NULL || !is_black(top, stride, format)) {
            black_since = 0;
            showing = 0;
            continue;
        }
        if (black_since == 0) {
            black_since = sceKernelGetSystemTimeLow() | 1;
        } else if (sceKernelGetSystemTimeLow() - black_since > DELAY_US) {
            draw(top, stride, format, frame++);
            shown_frame = frame;
            showing = 1;
            drawing = 1;
        }
    }
    return 0;
}

static void start_thread(void) {
    if (thread < 0) {
        /* Above the game's threads, to draw while they wait on the disc. */
        thread = sceKernelCreateThread("loading spinner", run, 0x16, 0x4000, PSP_THREAD_ATTR_USER, NULL);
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

void psp_loading_present(void *frame, int stride, int format) {
    if (showing && is_black(frame, stride, format)) {
        draw(frame, stride, format, shown_frame);
    }
}
