/* The part every PSP system dialog (savedata, message, keyboard, network)
 * shares: pspUtilityDialogCommon. Dialogs follow the console's settings,
 * the system language and which of X or O confirms, never fixed values. */

#ifndef PSP_DIALOG_H
#define PSP_DIALOG_H

#include <string.h>

#include <psputility.h>

static inline void psp_dialog_init_common(pspUtilityDialogCommon *base, unsigned size) {
    int language, swap;
    memset(base, 0, sizeof(*base));
    base->size = size;
    /* The fallbacks only matter if the system cannot be asked. */
    if (sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_LANGUAGE, &language) < 0) {
        language = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
    }
    if (sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_BUTTON_SWAP, &swap) < 0) {
        swap = PSP_UTILITY_ACCEPT_CROSS;
    }
    base->language = language;
    base->buttonSwap = swap;
    /* Thread priorities from the PSPSDK samples: above the game's threads. */
    base->graphicsThread = 0x11;
    base->accessThread = 0x13;
    base->fontThread = 0x12;
    base->soundThread = 0x10;
}

#endif
