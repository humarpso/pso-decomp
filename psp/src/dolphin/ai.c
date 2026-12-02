/* Dolphin SDK audio interface (AI) on the PSP: the 32 kHz stereo output MusyX
 * mixes into, played on the PSP's sample-rate-converting channel (the PSP has
 * one; the streamed music uses the 44.1 kHz channels, mp3_stream.cpp).
 *
 * MusyX hands AI one 5 ms buffer at a time (AIInitDMA, 160 stereo samples)
 * and is called back as each one starts playing, which drives its whole
 * synthesizer. A thread plays the buffers and makes those calls, two buffers
 * per output since the PSP channel takes multiples of 64 samples. */

#include <pspsdk.h>
#include <string.h>

#include <pspaudio.h>
#include <pspkernel.h>
#include <pspthreadman.h>

#include <dolphin/ai.h>
#include <dolphin/os.h>

#define RATE 32000
#define BLOCKS_PER_OUTPUT 2
#define MAX_BLOCK_BYTES 0x280
#define THREAD_PRIORITY 0x13 /* above the game's threads, like the AI interrupt */

static volatile AIDCallback dma_callback;
static volatile uaddr dma_addr;
static volatile u32 dma_length;
static SceUID thread = -1;
static volatile BOOL running;
static s16 output[BLOCKS_PER_OUTPUT * MAX_BLOCK_BYTES / 2] __attribute__((aligned(64)));

/* GameCube physical addresses (OSCachedToPhysical) back to pointers. */
static const u8 *buffer(uaddr addr) {
    if (addr & 0x80000000u) {
        addr += 0x80000000u;
    }
    return (const u8 *)addr;
}

static int run_dma(SceSize args, void *argp) {
    pspSdkDisableFPUExceptions(); /* NaN and overflow give NaN and infinity, as on the GameCube, instead of trapping */
    int samples = BLOCKS_PER_OUTPUT * (dma_length / 4);
    (void)args;
    (void)argp;
    if (sceAudioSRCChReserve(samples, RATE, 2) < 0) {
        OSReport("AI: no sample-rate-converting audio channel\n");
        running = FALSE;
        return 0;
    }
    while (running) {
        int i;
        for (i = 0; i < BLOCKS_PER_OUTPUT; i++) {
            u32 len = dma_length > MAX_BLOCK_BYTES ? MAX_BLOCK_BYTES : dma_length;
            memcpy((u8 *)output + i * len, buffer(dma_addr), len);
            if (dma_callback != NULL) {
                dma_callback();
            }
        }
        sceAudioSRCOutputBlocking(PSP_AUDIO_VOLUME_MAX, output);
    }
    sceAudioSRCChRelease();
    return 0;
}

void AIInit(u8 *stack) {
    (void)stack;
}

AIDCallback AIRegisterDMACallback(AIDCallback callback) {
    AIDCallback previous = dma_callback;
    dma_callback = callback;
    return previous;
}

void AIInitDMA(uaddr start_addr, u32 length) {
    dma_addr = start_addr;
    dma_length = length;
}

void AIStartDMA(void) {
    if (thread >= 0 || dma_length == 0) {
        return;
    }
    OSReport("AIStartDMA: %u-byte blocks\n", (unsigned)dma_length);
    running = TRUE;
    thread = sceKernelCreateThread("AI DMA", run_dma, THREAD_PRIORITY, 0x4000,
                                   PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU, NULL);
    if (thread >= 0) {
        sceKernelStartThread(thread, 0, NULL);
    }
}
