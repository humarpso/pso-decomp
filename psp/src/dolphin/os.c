/* Dolphin SDK OS library on the PSP: the memory arena, reporting, interrupts,
 * caches and the console's settings. The heap allocator on top of the arena
 * (OSInitAlloc, OSCreateHeap, OSAllocFromHeap, ...) is the SDK's own OSAlloc.c,
 * built unchanged. Time is in os_time.c. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include <pspkernel.h>
#include <psputils.h>

#include <dolphin/os.h>

/* ---------------------------------------------------------------------------
 * Arena
 *
 * The GameCube's arena is the main memory the executable does not use; the
 * game carves its frame buffers, GX FIFO and heaps out of it. On the PSP it is
 * one block from the C library's heap, as large as the heap allows minus what
 * the C library and the PSP libraries keep for themselves, taken after ARAM's
 * memory (ar.c) so the arena cannot crowd it out.
 * ------------------------------------------------------------------------- */

void __ARReserveMemory(void); /* ar.c */

#define ARENA_ALIGN 32
#define ARENA_MAX (48u << 20)
#define ARENA_RESERVE (2u << 20) /* left to malloc for newlib and the pspsdk libraries */
#define ARENA_STEP (256u << 10)

static u8 *arena_block;
static void *arena_lo;
static void *arena_hi;

static void init_arena(void) {
    u32 size;
    void *reserve;

    if (arena_block != NULL) {
        return;
    }
    __ARReserveMemory();
    /* Hold the reserve while taking the largest block that fits, so the
     * arena does not swallow what the rest of the program needs. */
    reserve = malloc(ARENA_RESERVE);
    for (size = ARENA_MAX; size >= ARENA_STEP; size -= ARENA_STEP) {
        arena_block = (u8 *)malloc(size + ARENA_ALIGN);
        if (arena_block != NULL) {
            break;
        }
    }
    free(reserve);
    if (arena_block == NULL) {
        OSPanic(__FILE__, __LINE__, "no memory for the arena\n");
    }
    arena_lo = (void *)(((uaddr)arena_block + ARENA_ALIGN - 1) & ~(uaddr)(ARENA_ALIGN - 1));
    arena_hi = (void *)(((uaddr)arena_lo + size) & ~(uaddr)(ARENA_ALIGN - 1));
    OSReport("PSP arena: %p-%p (%u KB)\n", arena_lo, arena_hi, (unsigned)(((u8 *)arena_hi - (u8 *)arena_lo) >> 10));
}

void *OSGetArenaLo(void) {
    init_arena();
    return arena_lo;
}

void *OSGetArenaHi(void) {
    init_arena();
    return arena_hi;
}

void OSSetArenaLo(void *addr) {
    init_arena();
    arena_lo = addr;
}

void OSSetArenaHi(void *addr) {
    init_arena();
    arena_hi = addr;
}

/* ---------------------------------------------------------------------------
 * Start-up and console settings
 * ------------------------------------------------------------------------- */

/* The bus runs at 162 MHz; the time base counts at a quarter of it. These
 * replace the weak low-memory variables the SDK headers define. */
u32 __OSBusClock = 162000000;
u32 __OSCoreClock = 486000000;

void __OSThreadInit(void); /* os_thread.c */

void OSInit(void) {
    init_arena();
    __OSThreadInit();
}

static u32 progressive_mode;
static u32 sound_mode = 1; /* stereo */

u32 OSGetProgressiveMode(void) {
    return progressive_mode;
}

void OSSetProgressiveMode(u32 on) {
    progressive_mode = on;
}

u32 OSGetSoundMode(void) {
    return sound_mode;
}

void OSSetSoundMode(u32 mode) {
    sound_mode = mode;
}

/* The PSP has no reset button; HOME exits through the callback in main.cpp. */
BOOL OSGetResetButtonState(void) {
    return FALSE;
}

void OSRegisterResetFunction(OSResetFunctionInfo *info) {
    (void)info;
}

void OSResetSystem(int reset, u32 resetCode, BOOL forceMenu) {
    OSReport("OSResetSystem(%d, 0x%08x, %d)\n", reset, (unsigned)resetCode, forceMenu);
    sceKernelExitGame();
}

/* ---------------------------------------------------------------------------
 * Reporting
 * ------------------------------------------------------------------------- */

void OSReport(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
}

/* Reports where the game gave up and stops its thread; HOME still exits. */
void OSPanic(const char *file, int line, const char *message, ...) {
    va_list args;
    printf("OSPanic in %s on line %d:\n", file, line);
    va_start(args, message);
    vprintf(message, args);
    va_end(args);
    printf("\n");
    for (;;) {
        sceKernelSleepThread();
    }
}

/* ---------------------------------------------------------------------------
 * Interrupts
 *
 * The game disables interrupts around critical sections, and sometimes waits
 * inside one (present_frame_and_wait_vsync waits for the retrace with them
 * off; on the GameCube a sleeping thread lets interrupts through). A PSP
 * thread cannot block with interrupts really suspended, so this is a flag:
 * the state the game saves and restores. What the GameCube's interrupts drive
 * (retrace callbacks, DVD and audio completions) runs in PSP threads instead,
 * and PSP threads are not time-sliced, so the game's own threads still only
 * switch where they block, as on the GameCube.
 * ------------------------------------------------------------------------- */

static volatile BOOL interrupts_enabled = TRUE;

BOOL OSDisableInterrupts(void) {
    BOOL previous = interrupts_enabled;
    interrupts_enabled = FALSE;
    return previous;
}

BOOL OSEnableInterrupts(void) {
    BOOL previous = interrupts_enabled;
    interrupts_enabled = TRUE;
    return previous;
}

BOOL OSRestoreInterrupts(BOOL level) {
    BOOL previous = interrupts_enabled;
    interrupts_enabled = level;
    return previous;
}

/* ---------------------------------------------------------------------------
 * Caches
 *
 * The GameCube flushes before the GPU, DSP or DVD reads memory and
 * invalidates after they write it. The PSP's equivalents work on 64-byte
 * lines; invalidating writes back too, so a partial line at either end keeps
 * the CPU's data next to the range.
 * ------------------------------------------------------------------------- */

void DCFlushRange(void *addr, u32 nBytes) {
    sceKernelDcacheWritebackInvalidateRange(addr, nBytes);
}

void DCFlushRangeNoSync(void *addr, u32 nBytes) {
    sceKernelDcacheWritebackInvalidateRange(addr, nBytes);
}

void DCStoreRange(void *addr, u32 nBytes) {
    sceKernelDcacheWritebackRange(addr, nBytes);
}

void DCStoreRangeNoSync(void *addr, u32 nBytes) {
    sceKernelDcacheWritebackRange(addr, nBytes);
}

void DCInvalidateRange(void *addr, u32 nBytes) {
    sceKernelDcacheWritebackInvalidateRange(addr, nBytes);
}

/* The locked cache is a scratch area the game only enables. */
void LCEnable(void) {
}

void PPCSync(void) {
    __sync_synchronize();
}
