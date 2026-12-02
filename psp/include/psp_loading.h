/* A spinner while the game waits on a synchronous disc read
 * (psp/src/loading_indicator.c). Calls nest; only the main thread's waits
 * should use them. */

#ifndef PSP_LOADING_H
#define PSP_LOADING_H

#ifdef __cplusplus
extern "C" {
#endif

void psp_loading_begin(void);
void psp_loading_end(void);
/* Once a frame (GXCopyDisp): frames stopping for a while shows it too. */
void psp_loading_frame(void);

#ifdef __cplusplus
}
#endif

#endif
