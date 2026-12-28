#pragma once

#include "common.h"
#include "config.h"

bool      fps_init(void);
void      fps_shutdown(void);

/* Runtime control (used by Graphics Options hooks & hotkeys) */
void      fps_set_limit(int limit);
void      fps_cycle_limit(void); /* also saves it */
void      fps_limit_name(int limit, char *out, size_t size);

/* Query live cutscene state (0x0213031c bit 0) */
bool      fps_is_in_cutscene(void);

/* Frame callback triggered once per main tick to attach late hooks (D3D9/Bink) */
typedef void (*TzFrameCallback)(void);
void      fps_set_frame_callback(TzFrameCallback cb);

/* The main thread's current frame: its number, its length in 60 Hz ticks (scaled by slow motion and
 * pauses like the game's own clocks), and the whole ticks its integer counters advance by */
uint32_t  fps_frame_number(void);
float     fps_frame_ticks(void);
uint32_t  fps_logic_ticks(void);
