/* Dolphin SDK DSP library on the PSP, for MusyX's one DSP task: a DSP that
 * is there and answers, but mixes nothing yet.
 *
 * MusyX boots its microcode with DSPAddTask and waits for the task's init
 * callback. Every audio frame it then mails the DSP a command list (two
 * mails: 0xBABE and the list's size, then its address); the DSP mixes the
 * voices into the next audio buffer and resumes the task, which calls the
 * task's resume callback. Here the resume comes at once and the audio buffer
 * keeps whatever was in it. A software mixer that runs the command list goes
 * where the second mail is handled. */

#include <dolphin/dsp.h>

static DSPTaskInfo *task;
static u32 pending_mail_high; /* the first half of a command list mail pair */

void DSPInit(void) {
}

DSPTaskInfo *DSPAddTask(DSPTaskInfo *info) {
    task = info;
    if (info->init_cb != NULL) {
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
