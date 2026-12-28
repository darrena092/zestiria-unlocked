#pragma once

#include "common.h"

/*
 * Makes the game's controller input go through our XInput exports.
 *
 * The game imports only XInputSetState from xinput1_3.dll. It reads pads through its
 * bundled SDL 2.0.3, which loads XInput1_4.dll by name (SDL_dxjoystick.c,
 * WIN_LoadXInputDLL), so without this our XInputGetState is never called.
 */

/* Redirect SDL2.dll's XInput1_4 load to this DLL. Only patches SDL2's import table,
 * so it is safe at DLL attach. */
void sdl_bridge_init(HMODULE self_module);

/* Hook an SDL2 dynapi entry (`A1 <slot_va> FF E0`: mov eax, [slot]; jmp eax). Only
 * lasts once SDL has initialized its table, i.e. after the first SDL call. */
bool sdl_hook_dynapi(void *export_addr, void *hook_fn, void **out_orig);
