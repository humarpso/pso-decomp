/* Dolphin SDK video interface on the PSP. The PSP's display also refreshes at
 * 59.94 Hz, so a retrace is a PSP vertical blank. The retrace callbacks (the
 * music sequencer's tick, MusicControl.cpp) run from a thread that wakes on
 * every vertical blank, where the GameCube runs them from the VI interrupt.
 * What reaches the screen is the GX layer's business; the frame buffer the
 * game hands over here is only recorded. */

#include <pspsdk.h>
#include <pspdisplay.h>
#include <pspkernel.h>

#include <dolphin/gx.h>
#include <dolphin/os.h>
#include <dolphin/vi.h>

#include "psp_profile.h"

static volatile VIRetraceCallback pre_retrace_callback;
static volatile VIRetraceCallback post_retrace_callback;
static void *next_frame_buffer;
static BOOL black;
static SceUID retrace_thread = -1;

static int run_retrace_callbacks(SceSize args, void *argp) {
    pspSdkDisableFPUExceptions(); /* NaN and overflow give NaN and infinity, as on the GameCube, instead of trapping */
    (void)args;
    (void)argp;
    for (;;) {
        VIRetraceCallback pre, post;
        u32 count;
        sceDisplayWaitVblankStart();
        count = (u32)sceDisplayGetVcount();
        pre = pre_retrace_callback;
        post = post_retrace_callback;
        if (pre != NULL) {
            pre(count);
        }
        if (post != NULL) {
            post(count);
        }
    }
    return 0;
}

void VIInit(void) {
    if (retrace_thread >= 0) {
        return;
    }
    OSReport("VIInit\n");
    /* Above the game's threads, like an interrupt. */
    retrace_thread = sceKernelCreateThread("VI retrace", run_retrace_callbacks, 0x18, 0x8000,
                                           PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU, NULL);
    if (retrace_thread >= 0) {
        sceKernelStartThread(retrace_thread, 0, NULL);
    }
}

void VIConfigure(const GXRenderModeObj *rm) {
    (void)rm;
}

void VIFlush(void) {
}

/* Not a profiler zone: CRI's ADX vblank thread waits here too, and zones
 * are the main thread's (gjSystem.c times the frame pacing wait). */
void VIWaitForRetrace(void) {
    sceDisplayWaitVblankStart();
}

u32 VIGetRetraceCount(void) {
    return (u32)sceDisplayGetVcount();
}

VIRetraceCallback VISetPreRetraceCallback(VIRetraceCallback callback) {
    VIRetraceCallback previous = pre_retrace_callback;
    pre_retrace_callback = callback;
    return previous;
}

VIRetraceCallback VISetPostRetraceCallback(VIRetraceCallback callback) {
    VIRetraceCallback previous = post_retrace_callback;
    post_retrace_callback = callback;
    return previous;
}

void VISetNextFrameBuffer(void *fb) {
    next_frame_buffer = fb;
}

void VISetBlack(BOOL on) {
    black = on;
}

/* Frame rendering, not field rendering: the next field is always the first. */
u32 VIGetNextField(void) {
    return 1;
}

u32 VIGetTvFormat(void) {
    return VI_NTSC;
}

/* No component cable: the game offers no progressive mode. */
u32 VIGetDTVStatus(void) {
    return 0;
}
