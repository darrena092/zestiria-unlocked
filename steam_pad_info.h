#pragma once

/*
 * Parser for Steam Input's virtual gamepad info file (the file named by the
 * SteamVirtualGamepadInfo environment variable). It tells which physical pad is
 * behind each virtual Xbox pad. Pure C so it can be unit-tested natively.
 */

#include <stddef.h>
#include <stdint.h>

#define STEAM_PAD_MAX_SLOTS 16

typedef struct {
    struct {
        uint16_t vid;   /* 0 = slot not listed */
        uint16_t pid;
    } slot[STEAM_PAD_MAX_SLOTS];
    int count;          /* number of slots listed */
} SteamPadInfo;

void steam_pad_info_parse(const char *text, size_t len, SteamPadInfo *out);

/* Vendor of the physical pad behind an XInput user index, 0 if unknown. When the
 * index is not listed and exactly one pad is, that pad is assumed. */
uint16_t steam_pad_info_vid_for(const SteamPadInfo *info, unsigned user_index);
