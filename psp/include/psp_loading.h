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
/* GXCopyDisp, for the frame about to show (uncached VRAM, its stride and
 * pixel format): while the picture shows over black frames, this one gets
 * it too, so it does not blink. */
void psp_loading_present(void *frame, int stride, int format);

#ifdef __cplusplus
}
#endif

#endif
