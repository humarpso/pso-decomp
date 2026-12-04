/* Dolphin SDK OS library on the PSP: the memory arena, reporting, interrupts,
 * caches and the console's settings. The heap allocator on top of the arena
 * (OSInitAlloc, OSCreateHeap, OSAllocFromHeap, ...) is the SDK's own OSAlloc.c,
 * built unchanged. Time is in os_time.c. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include <pspkernel.h>
#include <pspsysmem.h>
#include <psputils.h>

#include <dolphin/os.h>

/* ---------------------------------------------------------------------------
 * Memory blocks and the arena
 *
 * The large blocks the PSP build needs are kernel memory blocks from the user
 * partition, not the C library's heap, which keeps a fixed 2 MB for the C
 * library and small allocations (main.cpp). OSInit reserves them in order:
 * ARAM's budget (ar.c), the GE's vertex ring (gx.c), then the arena: the
 * GameCube's main memory the executable does not use, where the game puts its
 * frame buffers, GX FIFO and heaps. The arena gets what is free minus what the
 * kernel needs later (thread stacks, the codec modules sceUtilityLoadModule
 * loads).
 * ------------------------------------------------------------------------- */

void __ARReserveMemory(void); /* ar.c */
void __GXReserveMemory(void); /* gx.c */
void psp_musyx_reserve_memory(void); /* audio/musyx_sas.c */

#define ARENA_ALIGN 32
#define ARENA_MAX (48u << 20)
/* Left to the kernel outside the arena: thread stacks and modules came to
 * under 450 KB; NET_RESERVE more for the Wi-Fi modules and sceNet's pool,
 * kept in offline play too, so both modes run with the same memory. */
#if defined(PSO_PSP_TRACE) || defined(PSO_PSP_PROFILE)
/* Traced and profiling builds run under PSPLink, which stays resident and
 * takes about as much: the reserve goes to the game so the menus still fit. */
#define NET_RESERVE 0u
#else
#define NET_RESERVE (1536u << 10)
#endif
#define KERNEL_MARGIN ((640u << 10) + NET_RESERVE)

static void *arena_lo;
static void *arena_hi;

/* A block of `size` bytes aligned to `align` (at most 256), or NULL. */
void *psp_alloc_block(const char *name, u32 size, u32 align) {
    SceUID id = sceKernelAllocPartitionMemory(PSP_MEMORY_PARTITION_USER, name, PSP_SMEM_Low, size + align, NULL);
    uaddr p;
    if (id < 0) {
        OSReport("psp_alloc_block: no %u KB for %s (0x%08x, %u KB free)\n", (unsigned)(size >> 10), name,
                 (unsigned)id, (unsigned)(sceKernelMaxFreeMemSize() >> 10));
        return NULL;
    }
    p = (uaddr)sceKernelGetBlockHeadAddr(id);
    p = (p + align - 1) & ~(uaddr)(align - 1);
    OSReport("psp_alloc_block: %s at 0x%08x-0x%08x (%u KB)\n", name, (unsigned)p, (unsigned)(p + size),
             (unsigned)(size >> 10));
    return (void *)p;
}

static void init_arena(void) {
    u32 size;
    u8 *block;

    if (arena_lo != NULL) {
        return;
    }
    __ARReserveMemory();
    __GXReserveMemory();
    psp_musyx_reserve_memory();
    size = sceKernelMaxFreeMemSize();
    size = size > KERNEL_MARGIN + ARENA_ALIGN ? size - KERNEL_MARGIN - ARENA_ALIGN : 0;
    if (size > ARENA_MAX) {
        size = ARENA_MAX;
    }
    size &= ~(u32)(ARENA_ALIGN - 1);
    block = (u8 *)psp_alloc_block("OS arena", size, ARENA_ALIGN);
    if (block == NULL) {
        OSPanic(__FILE__, __LINE__, "no memory for the arena\n");
    }
    arena_lo = block;
    arena_hi = block + size;
    OSReport("PSP arena: %p-%p (%u KB); %u KB left free\n", arena_lo, arena_hi, (unsigned)(size >> 10),
             (unsigned)(sceKernelTotalFreeMemSize() >> 10));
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

/* The bus runs at 162 MHz; the time base counts at a quarter of it. The SDK
 * headers declare these weak (psp_compat.h's AT_ADDRESS), which makes the
 * definitions here weak too: the linker kept a zeroed copy, and every
 * OSTicksTo... divided by zero. OSInit sets them. */
u32 __OSBusClock;
u32 __OSCoreClock;

void __OSThreadInit(void); /* os_thread.c */

void OSInit(void) {
    OSReport("OSInit\n");
    __OSBusClock = 162000000;
    __OSCoreClock = 486000000;
    init_arena();
    __OSThreadInit();
    OSReport("OSInit: done\n");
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

void psp_umd_vlog(const char *format, va_list args);

/* To stdout (PSPLink) and, running from a UMD, to ms0:/PSO_UMD.TXT. */
void OSReport(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    va_start(args, fmt);
    psp_umd_vlog(fmt, args);
    va_end(args);
}

/* Reports where the game gave up and stops its thread; HOME still exits. */
void OSPanic(const char *file, int line, const char *message, ...) {
    va_list args;
    printf("OSPanic in %s on line %d:\n", file, line);
    va_start(args, message);
    vprintf(message, args);
    va_end(args);
    OSReport("OSPanic in %s on line %d:\n", file, line);
    va_start(args, message);
    psp_umd_vlog(message, args);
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

/* The game flushes, stores or invalidates memory it wrote for the GPU (a
 * texture it drew text into, one it loaded from disc): textures copied to
 * VRAM from there are stale (gx_texture.c). */
void psp_gx_texture_memory_written(const void *addr, u32 bytes);

void DCFlushRange(void *addr, u32 nBytes) {
    sceKernelDcacheWritebackInvalidateRange(addr, nBytes);
    psp_gx_texture_memory_written(addr, nBytes);
}

void DCFlushRangeNoSync(void *addr, u32 nBytes) {
    sceKernelDcacheWritebackInvalidateRange(addr, nBytes);
    psp_gx_texture_memory_written(addr, nBytes);
}

void DCStoreRange(void *addr, u32 nBytes) {
    sceKernelDcacheWritebackRange(addr, nBytes);
    psp_gx_texture_memory_written(addr, nBytes);
}

void DCStoreRangeNoSync(void *addr, u32 nBytes) {
    sceKernelDcacheWritebackRange(addr, nBytes);
    psp_gx_texture_memory_written(addr, nBytes);
}

void DCInvalidateRange(void *addr, u32 nBytes) {
    sceKernelDcacheWritebackInvalidateRange(addr, nBytes);
    psp_gx_texture_memory_written(addr, nBytes);
}

/* The locked cache is a scratch area the game only enables. */
void LCEnable(void) {
}

void PPCSync(void) {
    __sync_synchronize();
}
