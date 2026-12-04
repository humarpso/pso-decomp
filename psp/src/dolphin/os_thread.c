/* Dolphin SDK threads on the PSP. Each OSThread runs as a PSP thread. Both
 * schedulers run the highest-priority ready thread and never time-slice, so
 * the game's threads interleave as on the GameCube.
 *
 * Priorities: the GameCube's 0 (highest) to 31 map onto PSP priorities
 * 0x12 to 0x31, which puts the game's main thread (16) at 0x22. The VI
 * retrace thread (vi.c, 0x18) sits where a GameCube priority of 6 would.
 *
 * A GameCube thread starts suspended and runs once its suspend count drops to
 * zero (OSResumeThread). The PSP thread is started then; afterwards a thread
 * suspended by another one is suspended with sceKernelSuspendThread, and a
 * thread suspending itself sleeps until it is resumed. */

#include <pspsdk.h>
#include <stdio.h>
#include <string.h>

#include <pspkernel.h>
#include <pspthreadman.h>

#include <dolphin/os.h>

#define PSP_PRIORITY(gc) (0x12 + (gc))
#define GC_PRIORITY(psp) ((psp) - 0x12)
#define MAIN_PRIORITY 16
#define MIN_STACK 0x4000
#define MAX_THREADS 32

typedef struct {
    OSThread *thread;
    SceUID uid;
    void *(*func)(void *);
    void *param;
    BOOL started;
    BOOL sleeping; /* suspended itself: woken by OSResumeThread */
    BOOL kernel_suspended; /* sceKernelSuspendThread took: resume it */
} PspThread;

static PspThread threads[MAX_THREADS];
static OSThread main_thread;
static SceUID main_uid = -1;

static PspThread *find(OSThread *thread) {
    int i;
    for (i = 0; i < MAX_THREADS; i++) {
        if (threads[i].thread == thread) {
            return &threads[i];
        }
    }
    return NULL;
}

static int thread_entry(SceSize args, void *argp) {
    pspSdkDisableFPUExceptions(); /* NaN and overflow give NaN and infinity, as on the GameCube, instead of trapping */
    PspThread *t = *(PspThread **)argp;
    (void)args;
    t->thread->val = t->func(t->param);
    t->thread->state = OS_THREAD_STATE_MORIBUND;
    return 0;
}

/* The thread that called OSInit (or first asked) is the GameCube's main thread. */
static void init_main_thread(void) {
    if (main_uid >= 0) {
        return;
    }
    main_uid = sceKernelGetThreadId();
    memset(&main_thread, 0, sizeof(main_thread));
    main_thread.state = OS_THREAD_STATE_RUNNING;
    main_thread.priority = main_thread.base = MAIN_PRIORITY;
    sceKernelChangeThreadPriority(0, PSP_PRIORITY(MAIN_PRIORITY));
}

void __OSThreadInit(void) {
    init_main_thread();
}

BOOL OSCreateThread(OSThread *thread, void *(*func)(void *), void *param, void *stack, u32 stackSize,
                    OSPriority priority, u16 attr) {
    PspThread *t;
    char name[24];

    init_main_thread();
    if (priority < 0 || priority > 31) {
        return FALSE;
    }
    t = find(thread);
    if (t == NULL) {
        t = find(NULL);
    }
    if (t == NULL) {
        OSReport("OSCreateThread: more than %d threads\n", MAX_THREADS);
        return FALSE;
    }
    /* The PSP allocates the thread's stack itself; the game's goes unused. */
    sprintf(name, "OSThread %p", (void *)thread);
    t->uid = sceKernelCreateThread(name, thread_entry, PSP_PRIORITY(priority),
                                   stackSize < MIN_STACK ? MIN_STACK : stackSize,
                                   PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU, NULL);
    if (t->uid < 0) {
        OSReport("OSCreateThread: sceKernelCreateThread failed (0x%08x)\n", (unsigned)t->uid);
        return FALSE;
    }
    OSReport("OSCreateThread: %p priority %d\n", (void *)thread, (int)priority);
    memset(thread, 0, sizeof(*thread));
    thread->state = OS_THREAD_STATE_READY;
    thread->attr = attr;
    thread->suspend = 1;
    thread->priority = thread->base = priority;
    thread->stackBase = (u8 *)stack;
    thread->stackEnd = (u32 *)((u8 *)stack - stackSize);
    t->thread = thread;
    t->func = func;
    t->param = param;
    t->started = FALSE;
    t->sleeping = FALSE;
    t->kernel_suspended = FALSE;
    return TRUE;
}

OSThread *OSGetCurrentThread(void) {
    SceUID self;
    int i;
    init_main_thread();
    self = sceKernelGetThreadId();
    for (i = 0; i < MAX_THREADS; i++) {
        if (threads[i].thread != NULL && threads[i].uid == self) {
            return threads[i].thread;
        }
    }
    return &main_thread;
}

s32 OSResumeThread(OSThread *thread) {
    PspThread *t = find(thread);
    s32 previous = thread->suspend;
    if (t == NULL || previous <= 0) {
        return previous;
    }
    if (--thread->suspend > 0) {
        return previous;
    }
    thread->state = OS_THREAD_STATE_READY;
    if (!t->started) {
        PspThread *arg = t;
        t->started = TRUE;
        sceKernelStartThread(t->uid, sizeof(arg), &arg);
    } else if (t->sleeping) {
        t->sleeping = FALSE;
        sceKernelWakeupThread(t->uid);
    } else if (t->kernel_suspended) {
        t->kernel_suspended = FALSE;
        sceKernelResumeThread(t->uid);
    }
    return previous;
}

s32 OSSuspendThread(OSThread *thread) {
    PspThread *t = find(thread);
    s32 previous = thread->suspend++;
    if (t == NULL || previous > 0 || !t->started) {
        return previous;
    }
    if (t->uid == sceKernelGetThreadId()) {
        t->sleeping = TRUE;
        while (t->sleeping) {
            sceKernelSleepThread();
        }
    } else {
        /* refused for a thread that has already ended */
        t->kernel_suspended = sceKernelSuspendThread(t->uid) >= 0;
    }
    return previous;
}

OSPriority OSGetThreadPriority(OSThread *thread) {
    return thread->base;
}

BOOL OSSetThreadPriority(OSThread *thread, OSPriority priority) {
    PspThread *t;
    if (priority < 0 || priority > 31) {
        return FALSE;
    }
    thread->priority = thread->base = priority;
    if (thread == &main_thread) {
        sceKernelChangeThreadPriority(main_uid, PSP_PRIORITY(priority));
    } else if ((t = find(thread)) != NULL) {
        sceKernelChangeThreadPriority(t->uid, PSP_PRIORITY(priority));
    }
    return TRUE;
}

/* PSP threads only switch where they block, and the game does not block
 * between these calls, so there is nothing to hold off. */
s32 OSDisableScheduler(void) {
    return 0;
}

s32 OSEnableScheduler(void) {
    return 0;
}

s32 __OSReschedule(void) {
    return 0;
}

void OSInitThreadQueue(OSThreadQueue *queue) {
    queue->head = queue->tail = NULL;
}

/* Contexts: the GameCube saves floating-point registers in one around code
 * that runs from interrupts. PSP threads keep their own registers. */
static OSContext current_context;
static OSContext *current_context_ptr = &current_context;

void OSClearContext(OSContext *context) {
    (void)context;
}

OSContext *OSGetCurrentContext(void) {
    return current_context_ptr;
}

void OSSetCurrentContext(OSContext *context) {
    current_context_ptr = context;
}
