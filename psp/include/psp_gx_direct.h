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

/* A static triangle strip mesh built once as a GE block and drawn with the
 * current GX state (texture, material, lighting) under a model-view matrix,
 * its texture coordinates offset per draw: for meshes the game draws many
 * times a frame with only a translation and a texture scroll between them
 * (the Dragon's mounds, TObjBoss1MokoHill.cpp). */
typedef struct {
    f32 u, v;
    f32 nx, ny, nz;
    f32 x, y, z;
} PspStripVertex;
/* counts[strips]: each strip's vertices, in order in verts. Texture
 * coordinates are as given; the offsets of a draw are in 1 / 2^uv_frac. There
 * is no free: a list the GE has yet to run may still read the block, so a
 * block is built once and kept. */
void *psp_gx_strip_block_create(const PspStripVertex *verts, const u16 *counts, int strips, int uv_frac);
/* Draws the block under mv (the GX position and normal matrix 0, set back
 * to the identity after: the chunk drawing's), its coordinates offset by
 * (scroll_u, scroll_v) / 2^uv_frac. */
void psp_gx_strip_block_draw(void *block, const f32 (*mv)[4], s16 scroll_u, s16 scroll_v);

/* ChunkModelDraw.cpp: until cleared (chunk NULL), the strip chunk at `chunk`
 * draws from `block` (psp_gx_strip_block_draw, under the node's matrix)
 * instead of its vertices, scrolled by (scroll_u, scroll_v). */
void psp_chunk_set_strip_override(const s16 *chunk, void *block, s16 scroll_u, s16 scroll_v);

#ifdef __cplusplus
}
#endif

#endif
