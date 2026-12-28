#pragma once

#include <stdbool.h>

typedef enum {
    TZ_FPS_30       = 0, /* Faithful stock 30 FPS */
    TZ_FPS_60       = 1, /* Clean 60 FPS */
    TZ_FPS_VARIABLE = 2  /* High refresh / panel native (e.g. 175 Hz) */
} TzFpsMode;

typedef enum {
    TZ_HUD_SPAN     = 0, /* Expand virtual canvas so HUD uses 21:9 space unstretched */
    TZ_HUD_CENTERED = 1  /* Keep HUD centered in 16:9 */
} TzHudMode;

typedef enum {
    TZ_VSYNC_AUTO = 0,
    TZ_VSYNC_OFF  = 1,
    TZ_VSYNC_ON   = 2
} TzVsyncMode;

typedef struct {
    /* [Framerate] */
    TzFpsMode fps_mode;          /* Default: TZ_FPS_30 (faithful) */
    int variable_fps_cap;        /* 0 = auto-detect monitor refresh (e.g. 175 Hz), >0 = explicit cap */
    int cutscene_fps;            /* Default: 30 (0 = match gameplay) */
    TzVsyncMode vsync_mode;      /* auto / off / on */
    bool fix_high_fps_logic;     /* x87 float-timestep + Bresenham 60Hz + idiv velocity fix */

    /* [Ultrawide] */
    bool ultrawide_enabled;      /* Master toggle */
    int width;                   /* 0 = auto-detect desktop width */
    int height;                  /* 0 = auto-detect desktop height */
    bool borderless_fullscreen;  /* Use SDL borderless desktop fullscreen */
    float fov_multiplier;        /* 1.0 = exact Hor+ */
    TzHudMode hud_mode;          /* span or centered */
    bool cutscene_pillarbox;     /* Auto 16:9 pillarbox during in-engine cutscenes */
    bool movie_pillarbox;        /* Auto 16:9 pillarbox during Bink FMVs */
    bool menu_pillarbox;         /* Black out 16:9 side bars on non-ultrawide menus/title screen */

    /* [Enhancements] */
    int shadow_scale;            /* 1 = stock, 2 = 2x (up to 4096), 4 = 4x */
    float draw_distance_mult;    /* 1.0 = stock, 2.0 = 2x extended draw distance */
    int force_anisotropy;        /* 0 = stock, 2..16 = forced AF on D3D9 samplers */
    bool auto_hide_cursor;       /* Hide cursor on idle/controller */
    bool skip_splash;            /* Skip TOZSplash.bmp startup popup */

    /* [General] */
    bool enable_hotkeys;         /* F9: FPS mode, F10: HUD mode, F11: Cutscene pillarbox */
    bool log_to_file;            /* Write tz_patch.log */
    bool dump_options_lua;       /* Diagnostic: dump Options Lua scripts if detected */
} TzConfig;

extern TzConfig g_cfg;

void config_load(HMODULE self_module);
void config_save_fps_mode(TzFpsMode mode);
int  config_get_effective_gameplay_fps(void);
