/* Chunk strips straight into GE vertices (psp/src/dolphin/gx_draw.c), for the
 * game's chunk strip drawing (ChunkModelDraw.cpp, under __PSP__): the vertex
 * cache already holds what the GX calls would carry, so each vertex is
 * written once instead of going through GXPosition/GXNormal/GXTexCoord and
 * the decoder. The primitive then draws as any immediate one does (state,
 * batching, cutting). */

#ifndef PSP_GX_DIRECT_H
#define PSP_GX_DIRECT_H

#include "types.h"

/* gx_draw.c's GeVertex. */
typedef struct {
    f32 u, v;
    u32 color;
    f32 nx, ny, nz;
    f32 x, y, z;
} PspDirectVertex;

#ifdef __cplusplus
extern "C" {
#endif

/* 0: the current texture coordinate generation needs the GX path; 1: no
 * texture coordinates (u, v = 0); 2: texture coordinate 0 as given. */
int psp_gx_direct_mode(void);
/* The colour a vertex without its own takes (the channel's material). */
u32 psp_gx_direct_color(void);
/* A triangle strip of count vertices to fill; NULL: no vertex memory. */
PspDirectVertex *psp_gx_direct_begin(int count);
/* Draws the strip begun, count vertices filled. */
void psp_gx_direct_end(int count);

#ifdef __cplusplus
}
#endif

#endif
