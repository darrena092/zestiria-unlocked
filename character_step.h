#pragma once

#include "common.h"

/* Step character collision at 60 Hz whatever the frame rate. Call once, after fps_init. */
bool character_step_init(void);
