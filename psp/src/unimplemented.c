#include <stdio.h>

/* Called by the stubs (PSP_UNIMPLEMENTED) the first time each one runs.
 * Logs the function the PSP port still lacks on stdout (visible through
 * PSPLINK or an emulator's log) and returns, so the game keeps going. */
void psp_unimplemented(const char *name) {
    printf("unimplemented: %s\n", name);
}
