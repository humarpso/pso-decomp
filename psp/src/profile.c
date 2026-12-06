/* Frame profiling: see psp/include/psp_profile.h. Zones are for the game's
 * main thread only (no locking, no thread check: each would cost a system
 * call per zone); other threads use psp_prof_add. */

#ifdef PSO_PSP_PROFILE

#include <stdio.h>
#include <string.h>
#include <pspthreadman.h>

#include <pspkernel.h>

#include "psp_profile.h"

#define REPORT_FRAMES 120
#define MAX_ZONES 512
#define MAX_DEPTH 64
#define SHOWN 30

typedef struct {
    const char *kind;
    const char *name;
    unsigned long long self, total; /* microseconds since the last report */
    unsigned int calls;
} Zone;

typedef struct {
    Zone *zone;
    unsigned int start;
    unsigned int children; /* microseconds in zones inside it */
} Open;

static Zone zones[MAX_ZONES];
static Open stack[MAX_DEPTH];
static int depth;
static unsigned int frame_start, frames;
static volatile unsigned int flat_us[MAX_ZONES]; /* other threads, by zone index */
static unsigned long long frame_us;

unsigned int psp_prof_thread_cpu(void) {
    SceKernelThreadRunStatus st;
    memset(&st, 0, sizeof(st));
    st.size = sizeof(st);
    if (sceKernelReferThreadRunStatus(sceKernelGetThreadId(), &st) < 0) {
        return 0;
    }
    return st.runClocks.low;
}

unsigned int psp_prof_now(void) {
    return sceKernelGetSystemTimeLow();
}

static Zone *find(const char *kind, const char *name) {
    unsigned int h = (((unsigned int)kind >> 2) * 31u + ((unsigned int)name >> 2)) * 2654435761u % MAX_ZONES, n;
    for (n = 0; n < MAX_ZONES; n++, h = (h + 1) % MAX_ZONES) {
        Zone *z = &zones[h];
        if (z->name == name && z->kind == kind) {
            return z;
        }
        if (z->name == NULL) {
            z->kind = kind;
            z->name = name;
            return z;
        }
    }
    return NULL;
}

/* The main thread's stack (psp_prof_frame learns it): zones from other
 * threads (CRI's, the DVD's) would corrupt the stack of open zones. Until
 * the first frame every thread counts. */
static unsigned int main_stack_lo, main_stack_hi;

static int on_main_thread(void) {
    unsigned int sp = (unsigned int)__builtin_frame_address(0);
    return main_stack_hi == 0 || (sp >= main_stack_lo && sp < main_stack_hi);
}

void psp_prof_push(const char *kind, const char *name) {
    Open *o;
    if (!on_main_thread()) {
        return;
    }
    if (depth >= MAX_DEPTH) {
        depth++;
        return;
    }
    o = &stack[depth++];
    o->zone = find(kind, name != NULL ? name : "(null)");
    o->children = 0;
    o->start = sceKernelGetSystemTimeLow();
}

void psp_prof_pop(void) {
    Open *o;
    unsigned int dt;
    if (!on_main_thread()) {
        return;
    }
    if (depth <= 0) {
        return;
    }
    if (--depth >= MAX_DEPTH) {
        return;
    }
    o = &stack[depth];
    dt = sceKernelGetSystemTimeLow() - o->start;
    if (o->zone != NULL) {
        o->zone->total += dt;
        o->zone->self += dt > o->children ? dt - o->children : 0;
        o->zone->calls++;
    }
    if (depth > 0) {
        stack[depth - 1].children += dt;
    }
}

void psp_prof_add(const char *name, unsigned int us) {
    /* Other threads: a zone found by name only, its time kept apart from
     * the main thread's stack. The lookup can race with the main thread's
     * inserts; the worst case is one sample in a new entry. */
    Zone *z = find("thread", name);
    if (z != NULL) {
        flat_us[z - zones] += us;
    }
}

static void report(void) {
    static Zone *order[MAX_ZONES];
    int i, n = 0, shown;
    printf("prof: %u frames, %u.%u ms a frame\n", frames, (unsigned)(frame_us / frames / 1000),
           (unsigned)(frame_us / frames / 100 % 10));
    printf("prof:    self   total   calls  zone (ms and calls a frame)\n");
    for (i = 0; i < MAX_ZONES; i++) {
        Zone *z = &zones[i];
        if (z->name == NULL) {
            continue;
        }
        if (flat_us[i] != 0) {
            z->self += flat_us[i];
            z->total += flat_us[i];
            flat_us[i] = 0;
        }
        if (z->total != 0) {
            order[n++] = z;
        }
    }
    for (shown = 0; shown < SHOWN && shown < n; shown++) {
        int best = shown, k;
        Zone *z;
        for (k = shown + 1; k < n; k++) {
            if (order[k]->self > order[best]->self) {
                best = k;
            }
        }
        z = order[best];
        order[best] = order[shown];
        order[shown] = z;
        printf("prof: %4u.%02u %4u.%02u %7u.%u  %s %s\n", (unsigned)(z->self / frames / 1000),
               (unsigned)(z->self / frames / 10 % 100), (unsigned)(z->total / frames / 1000),
               (unsigned)(z->total / frames / 10 % 100), z->calls / frames, (z->calls * 10 / frames) % 10, z->kind,
               z->name);
    }
    for (i = 0; i < MAX_ZONES; i++) {
        zones[i].self = zones[i].total = 0;
        zones[i].calls = 0;
    }
}

void psp_prof_frame(void) {
    unsigned int now = sceKernelGetSystemTimeLow();
    if (main_stack_hi == 0) {
        SceKernelThreadInfo info;
        info.size = sizeof(info);
        if (sceKernelReferThreadStatus(sceKernelGetThreadId(), &info) >= 0) {
            main_stack_lo = (unsigned int)info.stack;
            main_stack_hi = main_stack_lo + (unsigned int)info.stackSize;
        }
    }
    if (frame_start != 0) {
        frame_us += now - frame_start;
        if (++frames == REPORT_FRAMES) {
            report();
            frames = 0;
            frame_us = 0;
        }
    }
    frame_start = now;
}

#endif
