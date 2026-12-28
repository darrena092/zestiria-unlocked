/*
 * File format as read by SDL2 src/joystick/SDL_steam_virtual_gamepad.c,
 * SDL_UpdateSteamVirtualGamepadInfo(): "[slot N]" headers followed by key=value
 * lines (name, VID, PID, type, handle); the first entry for a slot wins.
 */
#include "steam_pad_info.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void steam_pad_info_parse(const char *text, size_t len, SteamPadInfo *out)
{
    memset(out, 0, sizeof(*out));

    int slot = -1; /* -1 = lines before a header, or in a slot we ignore */
    size_t i = 0;
    while (i < len)
    {
        char line[256];
        size_t n = 0;
        for (; i < len && text[i] != '\r' && text[i] != '\n'; i++)
        {
            if (text[i] != '\0' && n + 1 < sizeof(line))
                line[n++] = text[i];
        }
        i++;
        line[n] = '\0';

        int new_slot;
        if (sscanf(line, "[slot %d]", &new_slot) == 1)
        {
            slot = (new_slot >= 0 && new_slot < STEAM_PAD_MAX_SLOTS &&
                    out->slot[new_slot].vid == 0) ? new_slot : -1;
        }
        else if (slot >= 0 && strncmp(line, "VID=", 4) == 0)
        {
            uint16_t vid = (uint16_t)strtoul(line + 4, NULL, 0);
            if (vid != 0 && out->slot[slot].vid == 0)
                out->count++;
            if (vid != 0)
                out->slot[slot].vid = vid;
        }
        else if (slot >= 0 && strncmp(line, "PID=", 4) == 0)
        {
            out->slot[slot].pid = (uint16_t)strtoul(line + 4, NULL, 0);
        }
    }
}

uint16_t steam_pad_info_vid_for(const SteamPadInfo *info, unsigned user_index)
{
    if (user_index < STEAM_PAD_MAX_SLOTS && info->slot[user_index].vid != 0)
        return info->slot[user_index].vid;
    if (info->count == 1)
    {
        for (int i = 0; i < STEAM_PAD_MAX_SLOTS; i++)
        {
            if (info->slot[i].vid != 0)
                return info->slot[i].vid;
        }
    }
    return 0;
}
