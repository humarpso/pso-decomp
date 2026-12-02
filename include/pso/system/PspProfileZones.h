#ifndef PSO_SYSTEM_PSPPROFILEZONES_H
#define PSO_SYSTEM_PSPPROFILEZONES_H

// Timed zones for the PSP's profiling builds (psp/include/psp_profile.h,
// make PSP_PROFILE=on); nothing on the GameCube or in other builds.
#if defined(__PSP__)
#include "psp_profile.h"
#else
#define PSP_PROF_PUSH(name)
#define PSP_PROF_PUSH_KIND(kind, name)
#define PSP_PROF_POP()
#define PSP_PROF_SCOPE(name)
#define PSP_PROF_SCOPE_FINE(name)
#define PSP_PROF_PUSH_FINE(name)
#define PSP_PROF_POP_FINE()
#endif

#endif
