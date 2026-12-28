#pragma once

#include "common.h"

/*
 * Native DualSense (PS5) controller support: input mapping + rumble.
 *
 * Implemented over the Windows HID stack (SetupAPI + HidD + CreateFile/ReadFile/
 * WriteFile). This is the most portable choice because Wine/Proton re-implements
 * that same stack on top of Linux hidraw, so one code path covers both platforms.
 *
 * Everything is lazy: no LoadLibrary / device I/O happens inside DllMain. The
 * reader thread is spawned on the first XInput call the game makes.
 */

/* One-time static init (critical section only). Safe to call from DLL attach. */
void dualsense_init(void);

/* Lazy: resolve HID APIs and start the reader thread. Idempotent. */
void dualsense_ensure_started(void);

/* Fill an XINPUT_STATE for user_index from the DualSense. Returns true if handled. */
bool dualsense_get_state(DWORD user_index, void *p_state);

/* Route an XINPUT_VIBRATION to the DualSense haptics. Returns true if handled. */
bool dualsense_set_state(DWORD user_index, const void *p_vibration);

/* Fill XINPUT_CAPABILITIES for the DualSense slot. Returns true if handled. */
bool dualsense_get_capabilities(DWORD user_index, DWORD flags, void *p_caps);

/* Whether a DualSense is currently the active device at the configured slot. */
bool dualsense_is_active(void);

/* Stop the reader thread and release the device (called from DLL detach). */
void dualsense_shutdown(void);
