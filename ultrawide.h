#pragma once

#include "common.h"
#include "config.h"

bool ultrawide_init(void);

/* Called from main loop each frame to lazily attach D3D9 device & Bink hooks */
void ultrawide_on_frame(void);

/* Query whether automatic 16:9 pillarboxing is currently active */
bool ultrawide_is_pillarbox_active(void);
bool ultrawide_is_menu_pillarbox_active(void);

/* Is the display wider than 16:9, so that bars, HUD layout and field of view settings do anything? */
bool ultrawide_is_wide(void);

void ultrawide_set_hud_mode(TzHudMode mode);
