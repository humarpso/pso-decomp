/* Frame profiling for the PSP build (psp/src/profile.c), with
 * make PSP_PROFILE=on. Off, every macro here is nothing.
 *
 * Zones are named (string literals: the pointer is the key) and nest on the
 * main thread: each gets its time with and without the zones inside it.
 * Every REPORT_FRAMES frames the log gets the frame time and the zones
 * taking the most time a frame:
 *
 *   prof: 120 frames, 98.4 ms a frame
 *   prof:   self  total  calls  zone
 *   prof:   31.2   31.2    1.0  gx: GE wait
 *   prof:   12.5   20.1  210.0  render TObjEneBm1Shark
 *
 * Other threads add their busy time to flat counters (psp_prof_add). */

#ifndef PSP_PROFILE_H
#define PSP_PROFILE_H

#ifdef __cplusplus
extern "C" {
#endif

#ifdef PSO_PSP_PROFILE

/* Opens a zone on the main thread: kind ("zone", "run", "render") and name
 * together are the key. Zones close in reverse order. */
void psp_prof_push(const char *kind, const char *name);
void psp_prof_pop(void);
/* Adds time spent elsewhere (another thread) to a flat counter. */
void psp_prof_add(const char *name, unsigned int us);
/* Microseconds, for psp_prof_add. */
unsigned int psp_prof_now(void);
/* Microseconds the calling thread has actually run (the kernel's count:
 * waits in the Media Engine, the audio output or file reads leave it out),
 * for psp_prof_add next to a thread's wall-clock zones. */
unsigned int psp_prof_thread_cpu(void);
/* Once a frame (GXCopyDisp): counts the frame and reports now and then. */
void psp_prof_frame(void);

#define PSP_PROF_PUSH(name) psp_prof_push("zone", name)
#define PSP_PROF_PUSH_KIND(kind, name) psp_prof_push(kind, name)
#define PSP_PROF_POP() psp_prof_pop()

#else

#define PSP_PROF_PUSH(name) ((void)0)
#define PSP_PROF_PUSH_KIND(kind, name) ((void)0)
#define PSP_PROF_POP() ((void)0)

#endif

#ifdef __cplusplus
}

/* A zone for the rest of the enclosing block. */
struct PspProfScope {
#ifdef PSO_PSP_PROFILE
    explicit PspProfScope(const char *name) { psp_prof_push("zone", name); }
    ~PspProfScope() { psp_prof_pop(); }
#else
    explicit PspProfScope(const char *) {}
#endif
};
#define PSP_PROF_CAT2(a, b) a##b
#define PSP_PROF_CAT(a, b) PSP_PROF_CAT2(a, b)
#define PSP_PROF_SCOPE(name) PspProfScope PSP_PROF_CAT(psp_prof_scope_, __LINE__)(name)
#if defined(PSO_PSP_PROFILE_FINE)
#define PSP_PROF_SCOPE_FINE(name) PSP_PROF_SCOPE(name)
#else
#define PSP_PROF_SCOPE_FINE(name) ((void)0)
#endif
#endif

/* Zones run hundreds of times a frame (each model, each draw list): only in
 * PSP_PROFILE=fine builds, their timing being a cost of its own. */
#if defined(PSO_PSP_PROFILE_FINE)
#define PSP_PROF_PUSH_FINE(name) PSP_PROF_PUSH(name)
#define PSP_PROF_POP_FINE() PSP_PROF_POP()
#else
#define PSP_PROF_PUSH_FINE(name) ((void)0)
#define PSP_PROF_POP_FINE() ((void)0)
#endif

#endif
