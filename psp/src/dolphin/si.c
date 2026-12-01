/* Dolphin SDK serial interface (SI) on the PSP: a bus with nothing plugged
 * in. The controller is the PSP's own (pad.c, through sceCtrl, not SI); what
 * the game looks for directly on SI, the ASCII keyboard (KBDXfer.c) and the
 * Game Boy Advance link (GbaDownloadRuntime.cpp), is never there. Every
 * channel answers "no response", which both treat as an empty port. */

#include <dolphin/os.h>
#include <dolphin/os/OSSerial.h>
#include <dolphin/si.h>

static u32 polling;

u32 SIProbe(s32 chan) {
    (void)chan;
    return SI_ERROR_NO_RESPONSE;
}

/* The answer comes at once rather than from the SI interrupt. */
u32 SIGetTypeAsync(s32 chan, SITypeCallback callback) {
    if (callback != NULL) {
        callback(chan, SI_ERROR_NO_RESPONSE);
    }
    return SI_ERROR_NO_RESPONSE;
}

u32 SIGetStatus(s32 chan) {
    (void)chan;
    return SI_ERROR_NO_RESPONSE;
}

BOOL SIGetResponse(s32 chan, void *data) {
    (void)chan;
    (void)data;
    return FALSE;
}

BOOL SIIsChanBusy(s32 chan) {
    (void)chan;
    return FALSE;
}

BOOL SITransfer(s32 chan, void *output, u32 outputBytes, void *input, u32 inputBytes,
                void (*callback)(s32, u32, struct OSContext *), OSTime time) {
    (void)chan;
    (void)output;
    (void)outputBytes;
    (void)input;
    (void)inputBytes;
    (void)callback;
    (void)time;
    return FALSE;
}

void SISetCommand(s32 chan, u32 command) {
    (void)chan;
    (void)command;
}

u32 SIEnablePolling(u32 poll) {
    u32 previous = polling;
    polling |= poll;
    return previous;
}

u32 SIDisablePolling(u32 poll) {
    u32 previous = polling;
    polling &= ~poll;
    return previous;
}

void SIRefreshSamplingRate(void) {
}

/* Polling handlers run when a device answers a poll; none ever does. */
BOOL SIRegisterPollingHandler(__OSInterruptHandler handler) {
    (void)handler;
    return TRUE;
}

BOOL SIUnregisterPollingHandler(__OSInterruptHandler handler) {
    (void)handler;
    return TRUE;
}
