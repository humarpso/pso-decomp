/* Where the PSP build's memory goes, for fitting the game in a PSP-1000's
 * 24 MB.
 *
 * OSAlloc.c calls the hooks below on every allocation and free from an OS
 * heap (the game's system heap, the texture heap, ...). They keep each
 * heap's bytes in use and its peak, log every allocation of LARGE_ALLOC bytes
 * or more and every failure, with the main thread's call sites when tracing
 * (trace.c), and print the whole picture (psp_memory_report) after the first
 * failure and every REPORT_FRAMES frames:
 *
 *   mem: heap 1: 2150 KB, 1880 KB used (peak 2101), 270 KB free, largest 140
 *   mem: MusyX 812/3072 KB (peak 900); ARAM 1210/2048 KB; C heap 600 KB;
 *        kernel 1700 KB free
 *
 * Call sites are module offsets: psp-addr2line -f -C -e build/psp/pso 0x... */

#include <malloc.h>
#include <stdio.h>

#include <pspsysmem.h>

#include <dolphin/os.h>

#define MAX_HEAPS 8
#define LARGE_ALLOC (32u << 10)
#define MAX_FAILURE_LINES 48
#define REPORT_FRAMES 1800 /* every 30 s at 60 frames a second */

s32 __psp_heap_stats(int heap, s32 *free_bytes, s32 *largest);         /* OSAlloc.c */
void psp_musyx_pool_usage(u32 *size, u32 *used, u32 *peak);            /* audio/musyx_sas.cpp */
void psp_aram_usage(u32 *budget, u32 *used);                           /* ar.c */
int psp_trace_callers(unsigned int *out, int n);                       /* trace.c */

extern char _ftext[];

static s32 heap_used[MAX_HEAPS];
static s32 heap_peak[MAX_HEAPS];
static u32 failures;
static int report_due;

static void print_callers(void) {
    unsigned int sites[8];
    int n = psp_trace_callers(sites, 8), i;
    if (n <= 0) {
        return;
    }
    printf("mem:   from");
    for (i = 0; i < n; i++) {
        printf(" 0x%08x", sites[i]);
    }
    printf("\n");
}

void __psp_heap_alloc_hook(int heap, u32 requested, s32 cell_size, void *ptr, void *caller) {
    u32 site = (u32)caller - (u32)_ftext;
    if (ptr == NULL) {
        failures++;
        if (failures <= MAX_FAILURE_LINES) {
            s32 free_bytes, largest;
            __psp_heap_stats(heap, &free_bytes, &largest);
            printf("mem: heap %d: no %u bytes (caller 0x%08x; %d KB free, largest %d KB)\n", heap,
                   (unsigned)requested, (unsigned)site, (int)(free_bytes >> 10), (int)(largest >> 10));
            print_callers();
        }
        if (failures == 1) {
            report_due = 1;
        }
        return;
    }
    if (heap >= 0 && heap < MAX_HEAPS) {
        heap_used[heap] += cell_size;
        if (heap_used[heap] > heap_peak[heap]) {
            heap_peak[heap] = heap_used[heap];
        }
    }
    if (requested >= LARGE_ALLOC) {
        printf("mem: heap %d: %u KB at %p (caller 0x%08x; %d KB in use)\n", heap, (unsigned)(requested >> 10), ptr,
               (unsigned)site, heap >= 0 && heap < MAX_HEAPS ? (int)(heap_used[heap] >> 10) : -1);
        print_callers();
    }
}

void __psp_heap_free_hook(int heap, s32 cell_size) {
    if (heap >= 0 && heap < MAX_HEAPS) {
        heap_used[heap] -= cell_size;
    }
}

void psp_memory_report(const char *why) {
    int heap;
    u32 size, used, peak, budget, aram_used;
    struct mallinfo mi = mallinfo();

    printf("mem: report (%s)\n", why);
    for (heap = 0; heap < MAX_HEAPS; heap++) {
        s32 free_bytes, largest;
        s32 heap_size = __psp_heap_stats(heap, &free_bytes, &largest);
        if (heap_size < 0) {
            continue;
        }
        printf("mem: heap %d: %d KB, %d KB used (peak %d), %d KB free, largest %d\n", heap, (int)(heap_size >> 10),
               (int)(heap_used[heap] >> 10), (int)(heap_peak[heap] >> 10), (int)(free_bytes >> 10),
               (int)(largest >> 10));
    }
    psp_musyx_pool_usage(&size, &used, &peak);
    psp_aram_usage(&budget, &aram_used);
    printf("mem: MusyX %u/%u KB (peak %u); ARAM %u/%u KB; C heap %u KB in use; kernel %u KB free\n",
           (unsigned)(used >> 10), (unsigned)(size >> 10), (unsigned)(peak >> 10), (unsigned)(aram_used >> 10),
           (unsigned)(budget >> 10), (unsigned)(mi.uordblks >> 10), (unsigned)(sceKernelTotalFreeMemSize() >> 10));
}

/* Once a frame, from GXCopyDisp. */
void psp_memory_frame(void) {
    static u32 frames;
    frames++;
    if (report_due || frames % REPORT_FRAMES == 60) {
        report_due = 0;
        psp_memory_report(frames % REPORT_FRAMES == 60 ? "periodic" : "after a failure");
    }
}
