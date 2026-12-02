/* A spinner while the screen stays black during loading
 * (psp/src/loading_indicator.c). Calls nest; only the main thread's waits
 * should use them. */

#ifndef PSP_LOADING_H
#define PSP_LOADING_H

#ifdef __cplusplus
extern "C" {
#endif

void psp_loading_begin(void);
void psp_loading_end(void);
/* Once a frame (GXCopyDisp). The spinner shows only on a black screen. */
void psp_loading_frame(void);

#ifdef __cplusplus
}
#endif

#endif
