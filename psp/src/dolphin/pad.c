/* Dolphin SDK controller library on the PSP: the PSP's own controls are the
 * controller in port 1, and the other ports are empty.
 *
 *   GameCube        PSP
 *   A B X Y         cross circle square triangle
 *   L R (analog)    L R (fully pressed or not)
 *   Z               select
 *   START           start
 *   D-pad           D-pad
 *   control stick   analog nub
 *   C stick         none
 */

#include <string.h>

#include <pspctrl.h>

#include <dolphin/pad.h>

#define STICK_DEAD_ZONE 24
#define STICK_RANGE 100 /* a GameCube stick reaches about +-100 */

static const struct {
    u32 psp;
    u16 gc;
} button_map[] = {
    {PSP_CTRL_CROSS, PAD_BUTTON_A},     {PSP_CTRL_CIRCLE, PAD_BUTTON_B}, {PSP_CTRL_SQUARE, PAD_BUTTON_X},
    {PSP_CTRL_TRIANGLE, PAD_BUTTON_Y},  {PSP_CTRL_LTRIGGER, PAD_TRIGGER_L}, {PSP_CTRL_RTRIGGER, PAD_TRIGGER_R},
    {PSP_CTRL_SELECT, PAD_TRIGGER_Z},   {PSP_CTRL_START, PAD_BUTTON_START}, {PSP_CTRL_UP, PAD_BUTTON_UP},
    {PSP_CTRL_DOWN, PAD_BUTTON_DOWN},   {PSP_CTRL_LEFT, PAD_BUTTON_LEFT}, {PSP_CTRL_RIGHT, PAD_BUTTON_RIGHT},
};

/* The nub's 0..255 (128 at rest) as a GameCube stick axis. */
static s8 stick_axis(int raw, int invert) {
    int v = raw - 128;
    if (invert) {
        v = -v;
    }
    if (v > -STICK_DEAD_ZONE && v < STICK_DEAD_ZONE) {
        return 0;
    }
    v = v > 0 ? v - STICK_DEAD_ZONE : v + STICK_DEAD_ZONE;
    v = v * STICK_RANGE / (128 - STICK_DEAD_ZONE);
    return (s8)(v > 127 ? 127 : v < -128 ? -128 : v);
}

BOOL PADInit(void) {
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    return TRUE;
}

u32 PADRead(PADStatus *status) {
    SceCtrlData ctrl;
    unsigned int i;

    memset(status, 0, sizeof(PADStatus) * PAD_MAX_CONTROLLERS);
    for (i = 1; i < PAD_MAX_CONTROLLERS; i++) {
        status[i].err = PAD_ERR_NO_CONTROLLER;
    }
    if (sceCtrlPeekBufferPositive(&ctrl, 1) < 0) {
        status[0].err = PAD_ERR_TRANSFER;
        return 0;
    }
    for (i = 0; i < sizeof(button_map) / sizeof(button_map[0]); i++) {
        if (ctrl.Buttons & button_map[i].psp) {
            status[0].button |= button_map[i].gc;
        }
    }
    status[0].stickX = stick_axis(ctrl.Lx, 0);
    status[0].stickY = stick_axis(ctrl.Ly, 1); /* the nub's Y grows downwards */
    status[0].triggerLeft = (ctrl.Buttons & PSP_CTRL_LTRIGGER) ? 0xFF : 0;
    status[0].triggerRight = (ctrl.Buttons & PSP_CTRL_RTRIGGER) ? 0xFF : 0;
    status[0].err = PAD_ERR_NONE;
    return 0;
}

/* The PSP has no rumble and nothing to calibrate. */
void PADControlMotor(s32 chan, u32 command) {
    (void)chan;
    (void)command;
}

void PADSetSpec(u32 spec) {
    (void)spec;
}

BOOL PADRecalibrate(u32 mask) {
    (void)mask;
    return TRUE;
}

BOOL PADReset(u32 mask) {
    (void)mask;
    return TRUE;
}
