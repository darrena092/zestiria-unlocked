#pragma once

#include "common.h"

bool ultrawide_init(void);

/* Called from main loop each frame to lazily attach D3D9 device & Bink hooks */
void ultrawide_on_frame(void);

/* Query whether automatic 16:9 pillarboxing is currently active */
bool ultrawide_is_pillarbox_active(void);
bool ultrawide_is_menu_pillarbox_active(void);

/* Runtime toggles (called from hotkeys) */
void ultrawide_toggle_hud_mode(void);
void ultrawide_toggle_cutscene_pillarbox(void);
