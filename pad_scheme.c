/*
 * Tales of Zestiria Unified Patch - keyboard / controller scheme selection
 */
#include "pad_scheme.h"
#include "common.h"
#include "config.h"
#include "memory.h"

#define VA_SCHEME_PLAYER1 0x00e61c84u /* int: 0 = keyboard, 1 = controller, 2 = other joystick */
#define VA_SCHEME_APPLIED 0x021bee8cu /* byte: cleared to make the game rebuild its device mapping */
#define VA_PAD_COUNT      0x0212f700u /* int: controllers the game has open, recounted on hot-plug */

/* The game zeroes the count while it rescans devices; only a longer gap is an unplug */
#define PAD_GONE_MS 500

void pad_scheme_select_controller(void)
{
    *(volatile int32_t *)mem_rebase(VA_SCHEME_PLAYER1) = 1;
    *(volatile uint8_t *)mem_rebase(VA_SCHEME_APPLIED) = 0;
}

void pad_scheme_on_frame(void)
{
    static bool  had_pad = false;
    static DWORD last_seen = 0;

    if (!g_cfg.auto_select_controller)
        return;

    /* The game's own count, not ours: with no pad open the mapping code would put the
     * scheme straight back to keyboard. */
    DWORD now = GetTickCount();
    if (*(volatile int32_t *)mem_rebase(VA_PAD_COUNT) <= 0)
    {
        if (had_pad && now - last_seen > PAD_GONE_MS)
            had_pad = false;
        return;
    }
    last_seen = now;
    if (had_pad)
        return;

    /* Once per connection, so choosing keyboard in the options afterwards sticks */
    had_pad = true;
    if (*(volatile int32_t *)mem_rebase(VA_SCHEME_PLAYER1) == 0)
    {
        tz_log("input: gamepad detected, selecting controller scheme");
        pad_scheme_select_controller();
    }
}
