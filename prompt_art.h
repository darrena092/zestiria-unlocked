#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Pictures the patch makes in memory: PlayStation button prompts from the game's own textures and our
 * drawings, and the label of our entry in the title menu. Plain C, no Windows calls.
 */

typedef struct {
    int      w, h;
    uint8_t *rgba; /* w * h * 4 bytes, straight alpha; NULL when empty */
} ArtImage;

void art_free(ArtImage *im);

/* First level of a DXT5 texture file */
bool art_decode_dds(const void *file, size_t size, ArtImage *out);

/* An uncompressed DDS file for D3DX to load; free() it */
void *art_encode_dds(const ArtImage *im, size_t *out_size);

/* The game's prompt atlas with PlayStation prompts from its console atlas */
bool art_make_prompt_atlas(const ArtImage *xbox, const ArtImage *playstation, ArtImage *out);

/* Turn the Controls screen's Xbox pad into a PlayStation one, in place */
bool art_make_diagram(ArtImage *im);

/* "Zestiria Unlocked" in the style of the title menu's entries, plain or highlighted */
bool art_make_title_label(bool highlighted, ArtImage *out);
