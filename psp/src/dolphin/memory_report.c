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
#include <string.h>

#include <pspsysmem.h>

#include <dolphin/os.h>

extern int psp_gx_debug_mode; /* gx.c: no periodic report while a diagnostic runs */

#define MAX_HEAPS 8
#define LARGE_ALLOC (32u << 10)
#define MAX_FAILURE_LINES 48
#define REPORT_FRAMES 1800 /* every 30 s at 60 frames a second */

s32 __psp_heap_stats(int heap, s32 *free_bytes, s32 *largest);         /* OSAlloc.c */
void psp_musyx_pool_usage(u32 *size, u32 *used, u32 *peak);            /* audio/musyx_sas.cpp */
void psp_aram_usage(u32 *budget, u32 *used);                           /* ar.c */
int psp_trace_callers(unsigned int *out, int n);                       /* trace.c */

extern char _ftext[];

/* Every live allocation of 1 KB or more, by address, with the call sites
 * that made it, for the report of what holds the heap (print_live). */
#ifdef PSO_PSP_TRACE /* call sites come from the trace; 96 KB the plain build keeps */
#define LIVE_SLOTS 4096
#else
#define LIVE_SLOTS 1
#endif
#define LIVE_MIN 1024
#define LIVE_SITES 4
typedef struct {
    void *ptr;
    u32 size;
    u32 site[LIVE_SITES];
} LiveBlock;
static LiveBlock live[LIVE_SLOTS];

static u32 live_hash(void *p) {
    return ((u32)p >> 5) * 2654435761u % LIVE_SLOTS;
}

static void live_add(void *p, u32 size, u32 caller) {
    u32 i = live_hash(p), n;
    for (n = 0; n < 64; n++, i = (i + 1) % LIVE_SLOTS) {
        if (live[i].ptr == NULL || live[i].ptr == (void *)1) {
            unsigned int sites[LIVE_SITES];
            int k, got = psp_trace_callers(sites, LIVE_SITES);
            live[i].ptr = p;
            live[i].size = size;
            for (k = 0; k < LIVE_SITES; k++) {
                live[i].site[k] = k < got ? sites[k] : 0;
            }
            if (got == 0) {
                live[i].site[0] = caller;
            }
            return;
        }
    }
}

static void live_remove(void *p) {
    u32 i = live_hash(p), n;
    for (n = 0; n < 64; n++, i = (i + 1) % LIVE_SLOTS) {
        if (live[i].ptr == p) {
            live[i].ptr = (void *)1; /* a tombstone keeps later probes going */
            return;
        }
        if (live[i].ptr == NULL) {
            return;
        }
    }
}

/* The call-site chains holding the most memory, largest first. */
static void print_live(void) {
    static LiveBlock group[256];
    static u32 group_count[256];
    int groups = 0, i, g, shown;
    u32 total = 0;
    for (i = 0; i < LIVE_SLOTS; i++) {
        const LiveBlock *b = &live[i];
        if (b->ptr == NULL || b->ptr == (void *)1) {
            continue;
        }
        total += b->size;
        for (g = 0; g < groups; g++) {
            if (memcmp(group[g].site, b->site, sizeof(b->site)) == 0) {
                break;
            }
        }
        if (g == groups) {
            if (groups == 256) {
                continue;
            }
            group[g] = *b;
            group[g].size = 0;
            group_count[g] = 0;
            groups++;
        }
        group[g].size += b->size;
        group_count[g]++;
    }
    printf("mem: live blocks of 1 KB or more: %u KB in %d call chains\n", (unsigned)(total >> 10), groups);
    for (shown = 0; shown < 24; shown++) {
        int best = -1;
        for (g = 0; g < groups; g++) {
            if (group[g].size != 0 && (best < 0 || group[g].size > group[best].size)) {
                best = g;
            }
        }
        if (best < 0) {
            break;
        }
        printf("mem:   %5u KB in %4u from 0x%08x 0x%08x 0x%08x 0x%08x\n", (unsigned)(group[best].size >> 10),
               (unsigned)group_count[best], (unsigned)group[best].site[0], (unsigned)group[best].site[1],
               (unsigned)group[best].site[2], (unsigned)group[best].site[3]);
        group[best].size = 0;
    }
}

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
            print_live(); /* what fills the heap, while it is full */
        }
        return;
    }
    if (requested >= LIVE_MIN) {
        live_add(ptr, (u32)cell_size, site);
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

void __psp_heap_free_hook(int heap, s32 cell_size, void *ptr) {
    if (heap >= 0 && heap < MAX_HEAPS) {
        heap_used[heap] -= cell_size;
    }
    if (cell_size >= LIVE_MIN) {
        live_remove(ptr);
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
    print_live();
}

/* Once a frame, from GXCopyDisp. */
void psp_memory_frame(void) {
    static u32 frames;
    frames++;
    if (report_due || (frames % REPORT_FRAMES == 60 && psp_gx_debug_mode == 0)) {
        report_due = 0;
        psp_memory_report(frames % REPORT_FRAMES == 60 ? "periodic" : "after a failure");
    }
}
