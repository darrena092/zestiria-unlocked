#pragma once

#include "common.h"

/*
 * The "Zestiria Unlocked" settings page.
 *
 * It is the game's own Graphics Settings page opened with our rows in place of the game's. The title menu
 * gets an entry for it (title_menu.c), and so does the field menu's Options page. The page's Lua code reads
 * and writes every row through GetConfigProfileInt / SetConfigProfileInt while the player browses, applies
 * on Confirm and puts the old values back on Back. Our rows follow that: what the page sets is only pending
 * until Confirm, which applies it and saves it to tz_patch.ini.
 */
typedef enum {
    OPT_FPS_LIMIT,
    OPT_CUTSCENE_FPS,
    OPT_CUTSCENE_BARS,
    OPT_HUD,
    OPT_FOV,
    OPT_PROMPTS,
    OPT_SHADOWS,
    OPT_DRAW_DISTANCE,
    OPT_COUNT
} TzOption;

/* Remember the values tz_patch.ini holds. Call once, after config_load. */
void options_menu_init(void);

/* Whether the next MENU_GRAPHICS_SETTINGS page to open is ours or the game's */
void options_menu_show_page(bool ours);

/* Lua source to run in place of a script the game loads; it calls `_tz_orig()`, the original chunk.
 * False: leave the script alone. */
bool options_menu_script(const char *chunk, char *buf, size_t size);

/* The config profile hooks: false when the parameter id is not one of ours */
bool options_menu_get(int param_id, int *out_value);
bool options_menu_set(int param_id, int value);

/* A hotkey changed the live value; saved says whether to write it to the INI as well */
void options_menu_live_changed(TzOption opt, bool saved);

/* The values to offer for an option, in order. Includes the INI's and the current one if they are not
 * among the usual ones. */
#define TZ_MAX_CHOICES 16
int  options_menu_choices(TzOption opt, int out[TZ_MAX_CHOICES]);
