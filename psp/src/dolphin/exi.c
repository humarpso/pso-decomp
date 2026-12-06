/* Dolphin SDK EXI library on the PSP. EXI itself is not emulated; the game
 * only asks what is plugged into serial port 1, where it finds the
 * broadband adapter that online play goes through (psp/src/network/). */

#include <dolphin/exi.h>

/* The broadband adapter's EXI device ID (ntUtl.cpp, get_network_adapter_type). */
#define EXI_BROADBAND_ADAPTER 0x04020200u

s32 EXIGetType(s32 chan, u32 dev, u32 *type) {
    if (chan == 0 && dev == 2) {
        *type = EXI_BROADBAND_ADAPTER;
        return 1;
    }
    *type = (u32)-1; /* nothing there */
    return 1;
}
