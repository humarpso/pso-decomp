/* The 640x480 layout on the PSP's 16:9 screen, for the game code (the
 * drawing side is psp/src/dolphin/gx_draw.c).
 *
 * The 3D view is psp_projection_widen wider than 4:3; the 2D layout keeps
 * its proportions in the middle of the screen, each UI object moved to the
 * side it is on (TObject's render walk). Positions projected from 3D
 * (project_world_to_screen) span the whole screen as 0..640 and need
 * psp_layout_x_from_screen to land on the layout. */

#ifndef PSP_WIDESCREEN_H
#define PSP_WIDESCREEN_H

#ifdef __cplusplus
extern "C" {
#endif

/* How much wider than 4:3 the screen is. */
#define PSP_WIDESCREEN_STRETCH ((480.0f / 272.0f) / (640.0f / 480.0f))

/* A screen x projected from 3D (0..640 across the whole screen) in the
 * layout's coordinates. */
static inline float psp_layout_x_from_screen(float x) {
    return 320.0f + (x - 320.0f) * PSP_WIDESCREEN_STRETCH;
}

/* Fixes the UI object being drawn at this horizontal shift (layout pixels)
 * instead of the side its first primitive is on: objects placed at 3D
 * positions use 0. */
void psp_ui_anchor_fix(float offset);

/* Places the UI object being drawn by its layout span x0..x1 (a window's
 * frame) unless its shift is decided already. */
void psp_ui_anchor_place(float x0, float x1);

/* The shift a UI object (a TObject) last drew with, 0 if none. */
float psp_ui_anchor_of(const void *object);

/* The layout pixels the screen has beyond 640 on each side. */
#define PSP_WIDESCREEN_EXTRA (0.5f * 640.0f * (PSP_WIDESCREEN_STRETCH - 1.0f))

/* Draws what follows, until psp_ui_anchor_end_fixed, shifted by `offset`
 * layout pixels, also outside the UI render walk (the loading picture). */
void psp_ui_anchor_begin_fixed(float offset);
void psp_ui_anchor_end_fixed(void);

#ifdef __cplusplus
}
#endif

#endif
