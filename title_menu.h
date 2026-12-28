#pragma once

#include "common.h"

/* Add "Zestiria Unlocked" to the title menu, under Graphics Settings. Call once, after mem_init. */
bool title_menu_init(void);

/* The texture to bind when the game binds `tex` (usually `tex` itself). Any thread. */
void *title_menu_map_texture(void *tex);
