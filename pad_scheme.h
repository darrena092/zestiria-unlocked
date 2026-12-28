#pragma once

/* Player 1's control scheme in the game's options (keyboard is the default, and the
 * game ignores pads while it is selected). Supported exe only; call on the game thread. */
void pad_scheme_select_controller(void);

/* Once per frame: select the controller scheme when a pad appears ([Controller] AutoSelectController) */
void pad_scheme_on_frame(void);
