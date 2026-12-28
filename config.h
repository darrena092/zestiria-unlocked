#pragma once

#include <stdbool.h>
#include <stddef.h>

/* A frame rate limit is a number of FPS or one of these. 30 is the stock game. */
#define TZ_FPS_UNLIMITED 0
#define TZ_FPS_DISPLAY   (-1) /* the display's refresh rate */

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
    int fps_limit;               /* 60 (default), 30 (stock), any other number, or TZ_FPS_* */
    int cutscene_fps;            /* Default: 0 (match gameplay FPS), >0 = cap during cutscenes */
    TzVsyncMode vsync_mode;      /* auto / off / on */
    bool fix_high_fps_logic;     /* x87 float-timestep + Bresenham 60Hz + idiv velocity fix */

    /* [Ultrawide] */
    bool ultrawide_enabled;      /* Follow resolutions wider than 16:9 (auto and 1); false = never */
    int width;                   /* 0 = the game's resolution setting */
    int height;                  /* 0 = the game's resolution setting */
    bool borderless_fullscreen;  /* Borderless at the display's own ultrawide resolution */
    float fov_multiplier;        /* 1.0 = exact Hor+ */
    TzHudMode hud_mode;          /* span or centered */
    bool cutscene_pillarbox;     /* Auto 16:9 pillarbox during in-engine cutscenes */
    bool movie_pillarbox;        /* Auto 16:9 pillarbox during Bink FMVs */

    /* [Enhancements] */
    int shadow_scale;            /* 1 = stock, 2 = 2x (up to 4096), 4 = 4x */
    float draw_distance_mult;    /* 1.0 = stock, 2.0 = 2x extended draw distance */
    int force_anisotropy;        /* 0 = stock, 2..16 = forced AF on D3D9 samplers */
    bool auto_hide_cursor;       /* Hide cursor on idle/controller */
    bool skip_splash;            /* Skip TOZSplash.bmp startup popup */

    /* [Controller] */
    bool dualsense_enabled;      /* Native DualSense input mapping + rumble via HID */
    int  dualsense_slot;         /* XInput user index the DualSense occupies (default 0) */
    bool touchpad_as_back;       /* Map DualSense touchpad click to Back */
    bool auto_select_controller; /* Keyboard -> controller scheme when a pad appears */
    bool debug_input;            /* Log DualSense button/stick changes to tz_patch.log */
    int  dualsense_glyphs;       /* Prompts: 0 = follow active controller, 1 = Xbox, 2 = PlayStation */

    /* [General] */
    bool enable_hotkeys;         /* F9: frame rate, F10: HUD mode, F11: Cutscene pillarbox */
    bool log_to_file;            /* Write tz_patch.log */
    bool dump_textures;          /* Diagnostic: log textures, save UI ones to tz_dump */
} TzConfig;

extern TzConfig g_cfg;

void config_load(HMODULE self_module);

/* Set one key in tz_patch.ini, leaving every other byte of the file as it is */
bool config_write_key(const char *section, const char *key, const char *value);

/* "display", "unlimited" or a number of FPS (30 to 1000) */
bool config_parse_fps_limit(const char *text, int *out_limit);
void config_format_fps_limit(int limit, char *out, size_t size);

/* The limit in FPS, with the display's rate filled in; 0 = no limit */
int  config_gameplay_fps(void);
int  config_display_hz(void);

/* The desktop's size when the game was started */
void config_desktop_size(int *out_w, int *out_h);

/* Was there no tz_patch.ini before this launch? */
bool config_is_first_launch(void);
