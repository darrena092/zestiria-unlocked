#pragma once

#include "common.h"

/* Initializes automated headless test runner if TZ_AUTOTEST_SCRIPT env var is set.
 * Completely dormant during normal user play. */
void autotest_init(void);
bool autotest_is_active(void);

/* Where screenshots go (no trailing backslash) */
const char *autotest_out_dir(void);

/* Called once per frame inside IDirect3DDevice9::Present */
void autotest_on_present(void *d3d_device, uint32_t bb_w, uint32_t bb_h);

/* Lazily attach SDL2 input hooks when active */
void autotest_on_frame(void);

/* Lua probe (test only): remembers the game's Lua state, and runs the probes once per main-thread frame */
void autotest_note_lua_state(void *lua_state);
void autotest_on_frame_time(void);

/* Virtual Xbox 360 controller state override for XInputGetState/Ex */
bool autotest_fill_xinput_state(DWORD user_index, void *p_xinput_state);
