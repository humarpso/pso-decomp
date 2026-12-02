/* Dolphin SDK DSP library on the PSP, for MusyX's one DSP task: a DSP that
 * is there and answers, but mixes nothing yet.
 *
 * MusyX boots its microcode with DSPAddTask and waits for the task's init
 * callback, which on the GameCube comes later, from the DSP interrupt: MusyX
 * clears its "init done" flag after DSPAddTask returns, then spins on it. So
 * the callback comes from a short-lived thread above the game's, which
 * preempts the spinning thread when its delay ends. Every audio frame it then mails the DSP a command list (two
 * mails: 0xBABE and the list's size, then its address); the DSP mixes the
 * voices into the next audio buffer and resumes the task, which calls the
 * task's resume callback. Here the resume comes at once and the audio buffer
 * keeps whatever was in it. A software mixer that runs the command list goes
 * where the second mail is handled. */

#include <pspsdk.h>
#include <dolphin/dsp.h>
#include <dolphin/os.h>

#include <pspkernel.h>
#include <pspthreadman.h>

#define INIT_DELAY_US 1000
#define INIT_PRIORITY 0x13

static DSPTaskInfo *task;

static int deliver_init(SceSize args, void *argp) {
    pspSdkDisableFPUExceptions(); /* NaN and overflow give NaN and infinity, as on the GameCube, instead of trapping */
    (void)args;
    (void)argp;
    sceKernelDelayThread(INIT_DELAY_US);
    if (task != NULL && task->init_cb != NULL) {
        task->init_cb(task);
    }
    sceKernelExitDeleteThread(0);
    return 0;
}
static u32 pending_mail_high; /* the first half of a command list mail pair */

void DSPInit(void) {
}

DSPTaskInfo *DSPAddTask(DSPTaskInfo *info) {
    SceUID thread;
    OSReport("DSPAddTask\n");
    task = info;
    thread = sceKernelCreateThread("DSP init", deliver_init, INIT_PRIORITY, 0x1000, PSP_THREAD_ATTR_USER, NULL);
    if (thread >= 0) {
        sceKernelStartThread(thread, 0, NULL);
    } else if (info->init_cb != NULL) {
        info->init_cb(info);
    }
    return info;
}

/* The DSP takes mail at once, so the mailbox is always empty. */
u32 DSPCheckMailToDSP(void) {
    return 0;
}

void DSPSendMailToDSP(u32 mail) {
    if ((mail >> 16) == 0xBABE) {
        pending_mail_high = mail;
        return;
    }
    if (pending_mail_high != 0) {
        /* mail is the command list's address: the frame is "mixed". */
        pending_mail_high = 0;
        if (task != NULL && task->res_cb != NULL) {
            task->res_cb(task);
        }
    }
}
