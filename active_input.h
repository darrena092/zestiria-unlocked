#pragma once

/* Which controller family the player is using, for choosing button prompts. */
#define TZ_INPUT_FAMILY_XBOX         0
#define TZ_INPUT_FAMILY_PLAYSTATION  1

/*
 * TZ_INPUT_FAMILY_* of the pad last used on the configured slot. PlayStation is
 * returned for a DualSense we read ourselves and for a PlayStation pad that Steam
 * Input presents as an Xbox one. Refreshed on each XInputGetState call by the game;
 * this only reads the cached value, so it is cheap and callable from any thread.
 *
 * While an autotest script drives the virtual pad there is no "last used" pad, so
 * a connected DualSense counts as PlayStation.
 */
int tz_input_active_family(void);
