#pragma once

#include <windows.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Logging (thread-safe Win32 file logger, safe to call after common_init) */
void tz_log_init(HMODULE self_module, bool enable_file);
void tz_log_shutdown(void);
void tz_log(const char *fmt, ...);

/* Install vectored exception handler to log fatal crashes to tz_patch.log */
void tz_install_crash_handler(void);

/* Directory containing our DLL (with trailing backslash) */
const char *tz_get_dll_dir(void);

/* Detect primary display native resolution & refresh rate */
void tz_get_desktop_mode(int *out_w, int *out_h, int *out_hz);
