/*
 * Zestiria Unlocked - DLL Entry Point
 */
#include "common.h"
#include "config.h"
#include "memory.h"
#include "options_menu.h"
#include "character_step.h"
#include "cutscene_anim.h"
#include "fps.h"
#include "title_menu.h"
#include "ultrawide.h"
#include "enhancements.h"
#include "dualsense.h"
#include "sdl_bridge.h"
#include "autotest.h"

static bool g_initialized = false;

/* The only game build whose code addresses this patch knows (no ASLR) */
#ifndef TZ_EXE_TIMESTAMP
#define TZ_EXE_TIMESTAMP     0x5660555Bu
#endif
#define TZ_EXE_IMAGE_SIZE    0x02FF7000u
#define TZ_EXE_IMAGE_BASE    0x00400000u

static bool is_supported_exe(void)
{
    const uint8_t *base = (const uint8_t *)GetModuleHandleA(NULL);
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE)
        return false;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return false;

    DWORD stamp = nt->FileHeader.TimeDateStamp;
    DWORD size = nt->OptionalHeader.SizeOfImage;
    if (stamp == TZ_EXE_TIMESTAMP && size == TZ_EXE_IMAGE_SIZE && (uintptr_t)base == TZ_EXE_IMAGE_BASE)
        return true;

    tz_log("UNSUPPORTED GAME VERSION: timestamp=0x%08lX size=0x%08lX base=0x%08X (expected 0x%08X / 0x%08X / 0x%08X)",
           stamp, size, (unsigned)(uintptr_t)base, TZ_EXE_TIMESTAMP, TZ_EXE_IMAGE_SIZE, TZ_EXE_IMAGE_BASE);
    return false;
}

static void patch_init(HMODULE self_module)
{
    if (g_initialized)
        return;
    g_initialized = true;

    config_load(self_module);
    options_menu_init();
    tz_log_init(self_module, g_cfg.log_to_file);
    tz_install_crash_handler();

    tz_log("=== Zestiria Unlocked starting ===");
    /* Controller support touches no game code, so it works with any build */
    dualsense_init();
    sdl_bridge_init(self_module);
    if (!is_supported_exe())
    {
        tz_log("=== No game patches applied; running as a plain XInput proxy ===");
        return;
    }
    if (!mem_init())
    {
        tz_log("FATAL: mem_init() failed");
        return;
    }

    tz_log("main module: base=0x%08X size=0x%08X",
           (unsigned)mem_image_base(), (unsigned)mem_image_size());

    if (fps_init())
    {
        cutscene_anim_init();
        if (g_cfg.fix_high_fps_logic)
            character_step_init();
    }
    ultrawide_init();
    title_menu_init();
    enhancements_init();
    autotest_init();

    /* Attach D3D9 device & Bink hooks lazily on the game's own frame thread */
    fps_set_frame_callback(ultrawide_on_frame);

    tz_log("=== Initialization complete ===");
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved)
{
    switch (fdwReason)
    {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hinstDLL);
        patch_init(hinstDLL);
        break;

    case DLL_PROCESS_DETACH:
        /* Non-NULL means the process is exiting: the other threads are already gone,
         * possibly while holding a lock, and the system reclaims everything. */
        if (lpvReserved != NULL)
            break;
        fps_shutdown();
        dualsense_shutdown();
        tz_log("=== Shutting down ===");
        tz_log_shutdown();
        break;

    default:
        break;
    }

    return TRUE;
}
