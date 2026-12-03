#ifndef PSP_COMPAT_H
#define PSP_COMPAT_H

/*
 * Force-included into every translation unit of the PSP build.
 *
 * Maps the Metrowerks CodeWarrior extensions and PowerPC intrinsics the
 * GameCube sources use onto GCC for the PSP's Allegrex (MIPS32) CPU, so the
 * game code compiles without PSP-specific edits.
 */

/* libstdc++'s <math.h> and <stdlib.h> wrappers pull the std:: overloads into
 * the global namespace, where they clash with the game's own (pow(f32, f32)).
 * The game wants the plain C headers. */
#define _GLIBCXX_INCLUDE_NEXT_C_HEADERS

#include "types.h"

/* GCC's va_list, not MSL's PowerPC one: MSL's stdarg.h is marked as included. */
#include <stdarg.h>
#define _STDARG_H_

/* The Dolphin SDK's types.h, minus its MSL C headers: the game gets newlib's. */
#define _DOLPHIN_TYPES_H_
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <math.h>
typedef char *Ptr;
typedef unsigned int uint;

/* The PSP port works at the SDK function level: the GameCube's hardware
 * registers do not exist, so the SDK header that declares them is skipped. */
#define _DOLPHIN_HW_REGS_H_

/* The GameCube's locked cache: 16 KB of on-chip memory at 0xE0000000 that the
 * game uses for its matrix stack (init_matrix_stack). The PSP's scratchpad is
 * the same: 16 KB of on-chip memory, at 0x00010000. */
#define LC_BASE_PREFIX 0x0001

/* CodeWarrior places a variable at a fixed address (`var : addr`): the OS
 * globals in low memory (__OSBusClock, DiskID, ...) and the GX write pipe.
 * Headers declare them that way, so every file that includes one defines the
 * variable; on the PSP each such definition is weak and they merge into one
 * zeroed variable. The platform layer gives one a value by defining it
 * normally (psp/src/), which overrides the weak ones. */
#undef AT_ADDRESS
#define AT_ADDRESS(addr) __attribute__((weak))

/* LAYOUT_ASSERT checks the GameCube's struct layout, which the PSP's ABI does
 * not reproduce (vtable placement, pointer-to-member size, padding).
 * PSO_PSP_LAYOUT_ASSERTS turns the checks back on to find the places that
 * depend on it. */
#ifndef PSO_PSP_LAYOUT_ASSERTS
#undef LAYOUT_ASSERT
#define LAYOUT_ASSERT(name, cond) typedef char name[1]
#endif

/* CodeWarrior section placement and weak linkage. Section names are a
 * GameCube linker detail; on the PSP everything goes where GCC puts it. */
#define __declspec(x)

/* PowerPC intrinsics. */
#ifdef __cplusplus
extern "C" {
#endif

static inline int __cntlzw(unsigned int x) { return x == 0 ? 32 : __builtin_clz(x); }
static inline double __fabs(double x) { return __builtin_fabs(x); }
static inline float __fabsf(float x) { return __builtin_fabsf(x); }
static inline int __abs(int x) { return x < 0 ? -x : x; }
/* PowerPC rotate-left-then-mask; mb and me number bits from the most significant (0) to 31. */
static inline unsigned int __psp_ppc_mask(int mb, int me) {
    unsigned int from_mb = 0xFFFFFFFFu >> mb, to_me = 0xFFFFFFFFu << (31 - me);
    return mb <= me ? (from_mb & to_me) : (from_mb | to_me);
}
static inline unsigned int __psp_rotl(unsigned int x, int sh) {
    sh &= 31;
    return sh ? (x << sh) | (x >> (32 - sh)) : x;
}
static inline int __rlwinm(int rs, int sh, int mb, int me) {
    return (int)(__psp_rotl((unsigned int)rs, sh) & __psp_ppc_mask(mb, me));
}
static inline int __rlwimi(int ra, int rs, int sh, int mb, int me) {
    unsigned int mask = __psp_ppc_mask(mb, me);
    return (int)((__psp_rotl((unsigned int)rs, sh) & mask) | ((unsigned int)ra & ~mask));
}
/* Cache-block hints and byte-reversed loads. The PSP is little-endian, so a
 * byte-reversed (little-endian) load on the GameCube is a plain load here. */
#define __dcbt(base, offset) ((void)(base), (void)(offset))
#define __dcbz(base, offset) memset((char *)(base) + (offset), 0, 32)
#define __dcbf(base, offset) ((void)(base), (void)(offset))
#define __dcbst(base, offset) ((void)(base), (void)(offset))
#define __dcbi(base, offset) ((void)(base), (void)(offset))
#define __sync() __sync_synchronize()
static inline unsigned short __lhbrx(const void *base, int offset) {
    return *(const unsigned short *)((const char *)base + offset);
}
static inline unsigned int __lwbrx(const void *base, int offset) {
    return *(const unsigned int *)((const char *)base + offset);
}
/* The GameCube's memcpy (Runtime/Src/__mem.c) copies backwards when the
 * destination is above the source, so overlapping copies work as memmove's
 * do, and the game relies on it: register_entity_by_id opens a gap in the
 * entity table with memcpy(&table[lo + 1], &table[lo], ...). newlib's memcpy
 * copies forwards and smears one entry over the rest (objects drop out of
 * collision, freed ones stay in). Game code gets memmove. */
#define memcpy(dst, src, n) memmove(dst, src, n)
static inline void *__memcpy(void *dst, const void *src, size_t n) { return memmove(dst, src, n); }

/* MSL internals the game uses directly (psp/src/runtime.cpp). */
extern unsigned char __upper_map[256];
extern unsigned char __lower_map[256];
int ansi_fp_abs(int x);

/* Reciprocal square root estimate; the exact value is fine where an estimate was asked for. */
static inline double __frsqrte(double x) { return (double)(1.0f / __builtin_sqrtf((float)x)); } /* single precision: the PSP has no double FPU */

/* Logs the name of a function that has no PSP implementation yet (psp/src/unimplemented.c). */
void psp_unimplemented(const char *name);

/* A lasting copy of a texture name, shared by equal names; NULL when the pool
 * is full (psp/src/runtime.cpp). */
const char *psp_intern_texture_name(const char *name);

/* A GameCube GVR texture (GBIX/GVRT/GVPL chunks) in the PSP's layout, for
 * textures that do not come from the disc (psp/src/render/texture_runtime.c):
 * the bytes the converted texture takes (0 if it cannot be converted), and
 * the conversion into a buffer that large (0, or -1 on bad data). */
u32 psp_gv_texture_size(const void *src, u32 len);
int psp_gv_texture_convert(const void *src, u32 len, void *dst);

#ifdef __cplusplus
}
#endif

/* Marks a function with no PSP implementation yet: logs its name the first
 * time it runs, then carries on. */
#define PSP_UNIMPLEMENTED()                \
    do {                                   \
        static int psp_unimplemented_seen; \
        if (!psp_unimplemented_seen) {     \
            psp_unimplemented_seen = 1;    \
            psp_unimplemented(__func__);   \
        }                                  \
    } while (0)

#endif
