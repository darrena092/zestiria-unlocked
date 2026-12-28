/*
 * Tales of Zestiria Unified Patch - DLL Entry Point
 */
#include "common.h"
#include "config.h"
#include "memory.h"
#include "fps.h"
#include "ultrawide.h"
#include "enhancements.h"
#include "autotest.h"

static bool g_initialized = false;

static void patch_init(HMODULE self_module)
{
    if (g_initialized)
        return;
    g_initialized = true;

    config_load(self_module);
    tz_log_init(self_module, g_cfg.log_to_file);
    tz_install_crash_handler();

    tz_log("=== Tales of Zestiria Unified Patch starting ===");
    if (!mem_init())
    {
        tz_log("FATAL: mem_init() failed");
        return;
    }

    tz_log("main module: base=0x%08X size=0x%08X",
           (unsigned)mem_image_base(), (unsigned)mem_image_size());

    fps_init();
    ultrawide_init();
    enhancements_init();
    autotest_init();

    /* Attach D3D9 device & Bink hooks lazily on the game's own frame thread */
    fps_set_frame_callback(ultrawide_on_frame);

    tz_log("=== Initialization complete ===");
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved)
{
    (void)lpvReserved;

    switch (fdwReason)
    {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hinstDLL);
        patch_init(hinstDLL);
        break;

    case DLL_PROCESS_DETACH:
        fps_shutdown();
        tz_log("=== Shutting down ===");
        tz_log_shutdown();
        break;

    default:
        break;
    }

    return TRUE;
}
