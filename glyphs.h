#pragma once

#include "common.h"

/*
 * PlayStation button prompts.
 *
 * The game loads its UI atlases with D3DXCreateTextureFromFileInMemoryEx. That call is
 * hooked and each source file identified by its CRC32. When <dll_dir>/glyphs/<crc32>.png
 * exists, a second texture is created from it, and SetTexture binds that one in place of
 * the original while PlayStation prompts are wanted. No game file is modified.
 */

/* Install the loader hook if d3dx9_43.dll is already loaded. Call once, from init. */
void glyphs_init(void);

/* Install the loader hook if glyphs_init could not. Cheap; call every frame. */
void glyphs_on_frame(void);

/* Decide once per frame which prompts to show, so a frame never mixes the two. */
void glyphs_on_present(void);

/* Is the pad in use a PlayStation one, or DualSenseGlyphs set to treat it as one? */
bool glyphs_playstation_wanted(void);

/* The texture to bind when the game binds `tex` (usually `tex` itself). */
void *glyphs_map_texture(void *tex);
