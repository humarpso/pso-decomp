/* Rendering cuts the PSP makes against the GameCube, for the game code. */

#ifndef PSP_RENDER_TUNING_H
#define PSP_RENDER_TUNING_H

/* The scene's sections draw to this share of the area's own distance, and
 * its fog starts and ends at this share of its own, so it hides where the
 * sections stop (TScene.cpp, SceneFog.cpp). */
#define PSP_SCENE_DISTANCE 0.45f

#endif
