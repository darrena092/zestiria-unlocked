#pragma once

#include "common.h"

/*
 * The patch's own rows in the game's Graphics Settings menu.
 *
 * The menu's Lua code reads and writes every row through GetConfigProfileInt / SetConfigProfileInt while
 * the player browses, applies on Confirm and puts the old values back on Back. The rows follow that:
 * what the menu sets is only pending until Confirm, which applies it and saves it to tz_patch.ini.
 */
typedef enum {
    OPT_FPS_LIMIT,
    OPT_CUTSCENE_FPS,
    OPT_CUTSCENE_BARS,
    OPT_HUD,
    OPT_FOV,
    OPT_PROMPTS,
    OPT_COUNT
} TzOption;

/* Remember the values tz_patch.ini holds. Call once, after config_load. */
void options_menu_init(void);

/* Lua source that adds the rows; it runs `_tz_orig()`, the menu's own MenuGraphicsSettingsCommon chunk */
bool options_menu_build_lua(char *buf, size_t size);

/* The config profile hooks: false when the parameter id is not one of ours */
bool options_menu_get(int param_id, int *out_value);
bool options_menu_set(int param_id, int value);

/* Confirm: apply and save everything that changed */
void options_menu_commit(void);

/* A hotkey changed the live value; saved says whether it wrote it to the INI as well */
void options_menu_live_changed(TzOption opt, bool saved);

/* The values to offer for an option, in order. Includes the INI's and the current one if they are not
 * among the usual ones. */
#define TZ_MAX_CHOICES 16
int  options_menu_choices(TzOption opt, int out[TZ_MAX_CHOICES]);
