#pragma once

#include "common.h"
#include "config.h"

bool      fps_init(void);
void      fps_shutdown(void);

/* Runtime control (used by Graphics Options hooks & hotkeys) */
void      fps_set_mode(TzFpsMode mode, bool persist);
TzFpsMode fps_get_mode(void);
void      fps_cycle_mode(void);

/* Query live cutscene state (0x0213031c bit 0) */
bool      fps_is_in_cutscene(void);

/* Frame callback triggered once per main tick to attach late hooks (D3D9/Bink) */
typedef void (*TzFrameCallback)(void);
void      fps_set_frame_callback(TzFrameCallback cb);
