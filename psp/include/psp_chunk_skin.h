/* Hardware skinning of weighted Ninja chunk models on the PSP (psp/src/
 * render/chunk_skin.cpp), from the game's chunk drawing (ChunkModelDraw.cpp,
 * under __PSP__). The resource converter (psp_resources/formats/skin.py)
 * gives such a tree bone chunks for vertex lists and a skin map after each
 * polygon list's end; see there for the layout. */

#ifndef PSP_CHUNK_SKIN_H
#define PSP_CHUNK_SKIN_H

#include "types.h"

/* The vertex list chunk that carries a bone. */
#define PSP_CHUNK_BONE 0xF0

/* Stores bone `slot`'s matrix, the current matrix times inv_rest (3x4), at
 * cache entries 2 slot and 2 slot + 1; returns the entries in use up to it. */
s32 psp_chunk_store_bone(void *cache, u32 slot, const f32 *inv_rest);

/* The skin map of the polygon list `list` belongs to (NULL if none). */
const void *psp_chunk_skin_map(const s16 *list);

/* Draws the strip chunk at `chunk` from its GE blocks, with the bones in
 * `cache`; `textured` strips skip drawing (and clear the strip marks) as the
 * game's textured strip drawing does. Returns 0 when the map has no blocks
 * for the chunk: the game draws it. */
s32 psp_chunk_draw_skinned(const void *map, const s16 *chunk, const void *cache, s32 textured);

#endif
