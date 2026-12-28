#pragma once

#include "common.h"

/* Stop cutscene animation from being interpolated across camera cuts. Call once, after fps_init. */
bool cutscene_anim_init(void);
