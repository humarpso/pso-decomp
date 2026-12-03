/* Function tracing for finding where the game stops (CMake PSO_PSP_TRACE).
 *
 * The game code is built with -finstrument-functions: every function calls
 * __cyg_profile_func_enter on entry. The first time a function is entered it
 * is logged ("T+ <function> <caller>"); a watchdog thread prints the most
 * recent entry and the number of calls every two seconds ("T? ..."), so a
 * game stuck in a loop shows where, and one that stopped calling anything
 * shows the last function it entered.
 *
 * Addresses are offsets in the module, as psp-addr2line takes them:
 *   psp-addr2line -f -C -e build/psp/pso 0x<offset>
 *
 * Output goes straight to sceIoWrite (stdout, PPSSPP's log), formatted here,
 * so it is safe from any thread and never enters the C library. */

#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <pspthreadman.h>

#define NO_TRACE __attribute__((no_instrument_function))
#define SEEN_SLOTS 32768

extern char _ftext[]; /* the module's base: the start of its code */

static unsigned int seen[SEEN_SLOTS];
static unsigned int seen_count;
static volatile unsigned int last_fn, last_site, calls;
/* The same for the main thread alone (the screen overlay: the audio threads
 * enter functions all the time and would hide where the game is). */
static volatile unsigned int main_fn, main_site, main_calls;
static volatile SceUID last_thread;
static int watchdog_started;

/* The main thread's call stack, for the memory report's allocation lines
 * (psp_trace_callers). Only entries whose frame lies on the main thread's
 * stack are pushed, so other threads leave it alone without a syscall. */
#define SHADOW_DEPTH 256
static unsigned int shadow_site[SHADOW_DEPTH];
static unsigned int shadow_depth;
static unsigned int main_stack_lo, main_stack_hi;

static NO_TRACE char *put_hex(char *p, unsigned int v) {
    int i;
    *p++ = '0';
    *p++ = 'x';
    for (i = 28; i >= 0; i -= 4) {
        *p++ = "0123456789abcdef"[(v >> i) & 15];
    }
    return p;
}

static NO_TRACE char *put_str(char *p, const char *s) {
    while (*s) {
        *p++ = *s++;
    }
    return p;
}

static NO_TRACE unsigned int offset(unsigned int addr) {
    return addr - (unsigned int)_ftext;
}

static NO_TRACE void log_line(const char *tag, unsigned int fn, unsigned int site, unsigned int extra, int has_extra) {
    char buf[96], *p = buf;
    p = put_str(p, tag);
    p = put_hex(p, offset(fn));
    *p++ = ' ';
    p = put_hex(p, offset(site));
    if (has_extra) {
        *p++ = ' ';
        p = put_hex(p, extra);
    }
    *p++ = '\n';
    sceIoWrite(1, buf, (SceSize)(p - buf));
}

/* Whether fn has been seen before; remembers it if not. */
static NO_TRACE int first_time(unsigned int fn) {
    unsigned int h = (fn >> 2) * 2654435761u, i;
    for (i = 0; i < 64; i++) {
        unsigned int slot = (h + i) & (SEEN_SLOTS - 1);
        if (seen[slot] == fn) {
            return 0;
        }
        if (seen[slot] == 0) {
            if (seen_count >= SEEN_SLOTS * 3 / 4) {
                return 0; /* full: stop logging new functions */
            }
            seen[slot] = fn;
            seen_count++;
            return 1;
        }
    }
    return 0;
}

NO_TRACE void __cyg_profile_func_enter(void *fn, void *site) {
    unsigned int f = (unsigned int)fn;
    last_fn = f;
    last_site = (unsigned int)site;
    calls++;
    {
        unsigned int sp = (unsigned int)__builtin_frame_address(0);
        if (sp - main_stack_lo < main_stack_hi - main_stack_lo) {
            main_fn = f;
            main_site = (unsigned int)site;
            main_calls++;
            if (shadow_depth < SHADOW_DEPTH) {
                shadow_site[shadow_depth] = (unsigned int)site;
            }
            shadow_depth++;
        }
    }
    if (first_time(f)) {
        log_line("T+ ", f, (unsigned int)site, 0, 0);
    }
}

NO_TRACE void __cyg_profile_func_exit(void *fn, void *site) {
    unsigned int sp = (unsigned int)__builtin_frame_address(0);
    (void)fn;
    (void)site;
    if (sp - main_stack_lo < main_stack_hi - main_stack_lo && shadow_depth > 0) {
        shadow_depth--;
    }
}

/* Up to n call sites (module offsets) of the main thread's innermost game
 * functions, innermost first; 0 when called from another thread. */
/* The latest function the main thread entered, its call site and the
 * main thread's entry count: the loading spinner shows them on screen. */
NO_TRACE void psp_trace_state(unsigned int *fn, unsigned int *site, unsigned int *count) {
    *fn = offset(main_fn);
    *site = offset(main_site);
    *count = main_calls;
}

NO_TRACE int psp_trace_callers(unsigned int *out, int n) {
    unsigned int sp = (unsigned int)__builtin_frame_address(0);
    int i = 0;
    unsigned int d;
    if (sp - main_stack_lo >= main_stack_hi - main_stack_lo) {
        return 0;
    }
    d = shadow_depth < SHADOW_DEPTH ? shadow_depth : SHADOW_DEPTH;
    while (i < n && d > 0) {
        out[i++] = offset(shadow_site[--d]);
    }
    return i;
}

static NO_TRACE int watchdog(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    for (;;) {
        sceKernelDelayThread(2000000);
        log_line("T? ", last_fn, last_site, calls, 1);
    }
    return 0;
}

/* Called from main() before the game starts. */
NO_TRACE void psp_trace_start(void) {
    SceUID thread;
    if (watchdog_started) {
        return;
    }
    watchdog_started = 1;
    {
        SceKernelThreadInfo info;
        info.size = sizeof(info);
        if (sceKernelReferThreadStatus(sceKernelGetThreadId(), &info) >= 0) {
            main_stack_lo = (unsigned int)info.stack;
            main_stack_hi = main_stack_lo + (unsigned int)info.stackSize;
        }
    }
    thread = sceKernelCreateThread("trace watchdog", watchdog, 0x11, 0x1000, PSP_THREAD_ATTR_USER, NULL);
    if (thread >= 0) {
        sceKernelStartThread(thread, 0, NULL);
    }
    sceIoWrite(1, "trace: on (T+ first entries, T? every 2 s)\n", 43);
}
