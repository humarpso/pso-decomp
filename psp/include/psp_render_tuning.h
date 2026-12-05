/* Rendering cuts the PSP makes against the GameCube, for the game code. */

#ifndef PSP_RENDER_TUNING_H
#define PSP_RENDER_TUNING_H

/* The scene's sections draw to this share of the area's own distance, and
 * its fog starts and ends at this share of its own, so it hides where the
 * sections stop (TScene.cpp, SceneFog.cpp). */
#define PSP_SCENE_DISTANCE 0.45f

/* Particle emitters putting out more than one particle a frame put out this
 * share of them (fewer, lighter effects: each particle is a draw), and none
 * spawn farther than PSP_PARTICLE_DISTANCE from the camera (the GameCube's:
 * 200). TParticleCtrl.cpp. */
#define PSP_PARTICLE_RATE 0.5f
#define PSP_PARTICLE_DISTANCE 140.0f

/* Map objects whose bounding sphere would cover less than this radius in
 * screen pixels are not drawn: a city view holds hundreds of small props in
 * the distance, each costing about 80 microseconds of CPU (TScene.cpp). */
#define PSP_MIN_OBJECT_PIXELS 2.0f

/* Whether a sphere in view space, v[3] and radius r, can be on screen: the
 * four side planes of the projection the GE draws the world with, and in front
 * of the camera (dolphin/gx.c). Map objects (TScene.cpp) and objects
 * (TObjBase.cpp) use it on top of the GameCube's own tests. */
#ifdef __cplusplus
extern "C" {
#endif
int psp_gx_sphere_on_screen(const float *v, float r);
/* The radius in screen pixels the sphere covers once projected. */
float psp_gx_sphere_pixels(const float *v, float r);
#ifdef __cplusplus
}
#endif

#endif
