/* The PSP's version of the Dolphin SDK's GXVert.h (it comes first on the
 * include path; gx.h includes it as <dolphin/gx/GXVert.h>).
 *
 * On the GameCube these functions write vertex data to GX's write-gather
 * FIFO, a hardware address. On the PSP every write goes to the GX
 * implementation's vertex collector (psp/src/dolphin/gx_draw.c), which keeps
 * the bytes in the FIFO's big-endian order and draws each primitive once
 * GXBegin's vertex count is in. Code that writes GXWGFifo directly (C++ only
 * in the game) reaches the same collector through the GXWGFifo object below. */

#ifndef _DOLPHIN_GXVERT
#define _DOLPHIN_GXVERT

#include <dolphin/types.h>

#ifdef __cplusplus
extern "C" {
#endif

void psp_gx_put8(u8 v);
void psp_gx_put16(u16 v);
void psp_gx_put32(u32 v);
void psp_gx_putf32(f32 v);

static inline void GXPosition3f32(f32 x, f32 y, f32 z) { psp_gx_putf32(x); psp_gx_putf32(y); psp_gx_putf32(z); }
static inline void GXPosition3u16(u16 x, u16 y, u16 z) { psp_gx_put16(x); psp_gx_put16(y); psp_gx_put16(z); }
static inline void GXPosition3s16(s16 x, s16 y, s16 z) { psp_gx_put16((u16)x); psp_gx_put16((u16)y); psp_gx_put16((u16)z); }
static inline void GXPosition3u8(u8 x, u8 y, u8 z) { psp_gx_put8(x); psp_gx_put8(y); psp_gx_put8(z); }
static inline void GXPosition3s8(s8 x, s8 y, s8 z) { psp_gx_put8((u8)x); psp_gx_put8((u8)y); psp_gx_put8((u8)z); }
static inline void GXPosition2f32(f32 x, f32 y) { psp_gx_putf32(x); psp_gx_putf32(y); }
static inline void GXPosition2u16(u16 x, u16 y) { psp_gx_put16(x); psp_gx_put16(y); }
static inline void GXPosition2s16(s16 x, s16 y) { psp_gx_put16((u16)x); psp_gx_put16((u16)y); }
static inline void GXPosition2u8(u8 x, u8 y) { psp_gx_put8(x); psp_gx_put8(y); }
static inline void GXPosition2s8(s8 x, s8 y) { psp_gx_put8((u8)x); psp_gx_put8((u8)y); }
static inline void GXPosition1x16(u16 index) { psp_gx_put16(index); }
static inline void GXPosition1x8(u8 index) { psp_gx_put8(index); }

static inline void GXNormal3f32(f32 x, f32 y, f32 z) { psp_gx_putf32(x); psp_gx_putf32(y); psp_gx_putf32(z); }
static inline void GXNormal3s16(s16 x, s16 y, s16 z) { psp_gx_put16((u16)x); psp_gx_put16((u16)y); psp_gx_put16((u16)z); }
static inline void GXNormal3s8(s8 x, s8 y, s8 z) { psp_gx_put8((u8)x); psp_gx_put8((u8)y); psp_gx_put8((u8)z); }
static inline void GXNormal1x16(u16 index) { psp_gx_put16(index); }
static inline void GXNormal1x8(u8 index) { psp_gx_put8(index); }

static inline void GXColor4u8(u8 r, u8 g, u8 b, u8 a) { psp_gx_put8(r); psp_gx_put8(g); psp_gx_put8(b); psp_gx_put8(a); }
static inline void GXColor3u8(u8 r, u8 g, u8 b) { psp_gx_put8(r); psp_gx_put8(g); psp_gx_put8(b); }
static inline void GXColor1u32(u32 clr) { psp_gx_put32(clr); }
static inline void GXColor1u16(u16 clr) { psp_gx_put16(clr); }
static inline void GXColor1x16(u16 index) { psp_gx_put16(index); }
static inline void GXColor1x8(u8 index) { psp_gx_put8(index); }

static inline void GXTexCoord2f32(f32 s, f32 t) { psp_gx_putf32(s); psp_gx_putf32(t); }
static inline void GXTexCoord2u16(u16 s, u16 t) { psp_gx_put16(s); psp_gx_put16(t); }
static inline void GXTexCoord2s16(s16 s, s16 t) { psp_gx_put16((u16)s); psp_gx_put16((u16)t); }
static inline void GXTexCoord2u8(u8 s, u8 t) { psp_gx_put8(s); psp_gx_put8(t); }
static inline void GXTexCoord2s8(s8 s, s8 t) { psp_gx_put8((u8)s); psp_gx_put8((u8)t); }
static inline void GXTexCoord1f32(f32 s) { psp_gx_putf32(s); }
static inline void GXTexCoord1u16(u16 s) { psp_gx_put16(s); }
static inline void GXTexCoord1s16(s16 s) { psp_gx_put16((u16)s); }
static inline void GXTexCoord1x16(u16 index) { psp_gx_put16(index); }
static inline void GXTexCoord1x8(u8 index) { psp_gx_put8(index); }

static inline void GXMatrixIndex1u8(u8 index) { psp_gx_put8(index); }

static inline void GXEnd(void) {}

#ifdef __cplusplus
}

/* GXWGFifo.f32 = x and the like, as the game writes them, sent to the collector. */
struct PspGXFifo {
    struct U8 { void operator=(::u8 v) { psp_gx_put8(v); } } u8;
    struct S8 { void operator=(::s8 v) { psp_gx_put8((::u8)v); } } s8;
    struct U16 { void operator=(::u16 v) { psp_gx_put16(v); } } u16;
    struct S16 { void operator=(::s16 v) { psp_gx_put16((::u16)v); } } s16;
    struct U32 { void operator=(::u32 v) { psp_gx_put32(v); } } u32;
    struct S32 { void operator=(::s32 v) { psp_gx_put32((::u32)v); } } s32;
    struct F32 { void operator=(::f32 v) { psp_gx_putf32(v); } } f32;
};
extern "C" PspGXFifo GXWGFifo;
#endif

#endif
