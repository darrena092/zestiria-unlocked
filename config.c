#include "common.h"
#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

TzConfig g_cfg;
static char g_ini_path[MAX_PATH] = {0};
static int  g_detected_hz = 60;

static const char *DEFAULT_INI_CONTENT =
    "; Tales of Zestiria Unified Patch Configuration (tz_patch.ini)\r\n"
    "; Delete this file to regenerate defaults.\r\n"
    "\r\n"
    "[Framerate]\r\n"
    "; 0 = 30 FPS (faithful default), 1 = 60 FPS, 2 = Variable / Native Refresh Rate\r\n"
    "FPSMode = 0\r\n"
    "; Cap used when FPSMode = 2 (Variable). 0 = auto-detect monitor refresh (e.g. 175 Hz)\r\n"
    "VariableFPSCap = 0\r\n"
    "; Framerate cap during in-engine cutscenes (0 = match gameplay; 30 = force stock-faithful 30 FPS)\r\n"
    "CutsceneFPS = 0\r\n"
    "; VSync override: auto, off, on\r\n"
    "VSync = auto\r\n"
    "; Convert integer timestep reads to continuous float + 60Hz Bresenham accumulator for >60 FPS\r\n"
    "FixHighFPSLogic = 1\r\n"
    "\r\n"
    "[Ultrawide]\r\n"
    "Enabled = 1\r\n"
    "; 0 = auto-detect desktop resolution (e.g. 3440x1440)\r\n"
    "Width = 0\r\n"
    "Height = 0\r\n"
    "BorderlessFullscreen = 1\r\n"
    "; Additional FOV multiplier on top of true Hor+ scaling (1.0 = exact Hor+)\r\n"
    "FOVMultiplier = 1.0\r\n"
    "; HUD layout on ultrawide: span (uses 21:9 screen space unstretched) or centered (16:9 box)\r\n"
    "HudMode = span\r\n"
    "; Automatically drop to 16:9 pillarboxed during in-engine cutscenes and Bink movies\r\n"
    "CutscenePillarbox = 1\r\n"
    "MoviePillarbox = 1\r\n"
    "; Black out side bars on 16:9 menus & Title Screen so no artwork seams show\r\n"
    "MenuPillarbox = 1\r\n"
    "; Duration (ms) of the animated 21:9 <-> 16:9 bar transition (0 = instant snap)\r\n"
    "PillarboxTransitionMs = 400\r\n"
    "\r\n"
    "[Enhancements]\r\n"
    "; Shadow map scale multiplier: 1 (stock), 2 (1024/2048/4096), 4 (capped at 4096)\r\n"
    "ShadowScale = 2\r\n"
    "; Draw distance / far-clip multiplier (1.0 = stock, 2.0 = extended)\r\n"
    "DrawDistanceMultiplier = 2.0\r\n"
    "; Force Anisotropic Filtering on D3D9 samplers (0 = stock, 16 = 16x AF)\r\n"
    "ForceAnisotropy = 16\r\n"
    "; Automatically hide mouse cursor after idle\r\n"
    "AutoHideCursor = 1\r\n"
    "; Skip TOZSplash.bmp startup popup\r\n"
    "SkipSplash = 1\r\n"
    "\r\n"
    "[Controller]\r\n"
    "; Native DualSense (PS5) support: input mapping + rumble via HID (works on Windows & Proton)\r\n"
    "DualSenseEnabled = 1\r\n"
    "; XInput user index the DualSense occupies (0..3)\r\n"
    "DualSenseSlot = 0\r\n"
    "; Map the DualSense touchpad click to Back\r\n"
    "TouchpadAsBack = 0\r\n"
    "; Select the game's controller scheme when a gamepad is connected (0 = leave the game's setting alone)\r\n"
    "AutoSelectController = 1\r\n"
    "; Log every DualSense button press and stick direction to tz_patch.log (0 = off, 1 = on)\r\n"
    "DebugInput = 0\r\n"
    "; Button prompts: 0 = follow the controller in use, 1 = always Xbox, 2 = always PlayStation\r\n"
    "DualSenseGlyphs = 0\r\n"
    "\r\n"
    "[General]\r\n"
    "; Hotkeys: F9 = cycle FPS (30/60/Native), F10 = toggle HUD (Span/Centered), F11 = toggle Cutscene 16:9\r\n"
    "EnableHotkeys = 1\r\n"
    "LogToFile = 1\r\n"
    "; Diagnostic: save loaded UI textures to tz_dump and log every texture (slows loading)\r\n"
    "DumpTextures = 0\r\n";

static int str_ieq(const char *a, const char *b)
{
    while (*a && *b)
    {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static void write_default_ini_if_missing(const char *path)
{
    DWORD attr = GetFileAttributesA(path);
    if (attr != INVALID_FILE_ATTRIBUTES)
        return;

    HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE)
    {
        DWORD written = 0;
        WriteFile(f, DEFAULT_INI_CONTENT, (DWORD)strlen(DEFAULT_INI_CONTENT), &written, NULL);
        CloseHandle(f);
    }
}

static float read_ini_float(const char *section, const char *key, float def_val)
{
    char buf[64];
    GetPrivateProfileStringA(section, key, "", buf, sizeof(buf), g_ini_path);
    if (buf[0] == '\0')
        return def_val;
    char *end = NULL;
    float v = strtof(buf, &end);
    return (end != buf) ? v : def_val;
}

void config_load(HMODULE self_module)
{
    /* Set faithful defaults first */
    memset(&g_cfg, 0, sizeof(g_cfg));
    g_cfg.fps_mode              = TZ_FPS_30;
    g_cfg.variable_fps_cap      = 0;
    g_cfg.cutscene_fps          = 0; /* follow gameplay FPS */
    g_cfg.vsync_mode            = TZ_VSYNC_AUTO;
    g_cfg.fix_high_fps_logic    = true;

    g_cfg.ultrawide_enabled     = true;
    g_cfg.width                 = 0;
    g_cfg.height                = 0;
    g_cfg.borderless_fullscreen = true;
    g_cfg.fov_multiplier        = 1.0f;
    g_cfg.hud_mode              = TZ_HUD_SPAN;
    g_cfg.cutscene_pillarbox    = true;
    g_cfg.movie_pillarbox       = true;
    g_cfg.menu_pillarbox        = true;
    g_cfg.pillarbox_transition_ms = 400;

    g_cfg.shadow_scale          = 2;
    g_cfg.draw_distance_mult    = 2.0f;
    g_cfg.force_anisotropy      = 16;
    g_cfg.auto_hide_cursor      = true;
    g_cfg.skip_splash           = true;

    g_cfg.dualsense_enabled     = true;
    g_cfg.dualsense_slot        = 0;
    g_cfg.touchpad_as_back      = false;
    g_cfg.auto_select_controller = true;
    g_cfg.debug_input           = false;
    g_cfg.dualsense_glyphs      = 0;

    g_cfg.enable_hotkeys        = true;
    g_cfg.log_to_file           = true;
    g_cfg.dump_textures         = false;

    /* Resolve DLL directory for INI path */
    char full_path[MAX_PATH];
    DWORD len = GetModuleFileNameA(self_module, full_path, MAX_PATH);
    if (len > 0 && len < MAX_PATH)
    {
        char *slash = strrchr(full_path, '\\');
        if (slash)
        {
            size_t dir_len = (size_t)(slash - full_path) + 1;
            if (dir_len + 13 < sizeof(g_ini_path))
            {
                memcpy(g_ini_path, full_path, dir_len);
                memcpy(g_ini_path + dir_len, "tz_patch.ini", 13);
            }
        }
    }
    if (g_ini_path[0] == '\0')
        snprintf(g_ini_path, sizeof(g_ini_path), "tz_patch.ini");

    write_default_ini_if_missing(g_ini_path);

    int fps_mode = (int)GetPrivateProfileIntA("Framerate", "FPSMode", 0, g_ini_path);
    if (fps_mode < 0) fps_mode = 0;
    if (fps_mode > 2) fps_mode = 2;
    g_cfg.fps_mode = (TzFpsMode)fps_mode;

    g_cfg.variable_fps_cap   = (int)GetPrivateProfileIntA("Framerate", "VariableFPSCap", 0, g_ini_path);
    g_cfg.cutscene_fps       = (int)GetPrivateProfileIntA("Framerate", "CutsceneFPS", 0, g_ini_path);
    g_cfg.fix_high_fps_logic = GetPrivateProfileIntA("Framerate", "FixHighFPSLogic", 1, g_ini_path) != 0;

    char strbuf[64];
    GetPrivateProfileStringA("Framerate", "VSync", "auto", strbuf, sizeof(strbuf), g_ini_path);
    if (str_ieq(strbuf, "off") || str_ieq(strbuf, "0"))
        g_cfg.vsync_mode = TZ_VSYNC_OFF;
    else if (str_ieq(strbuf, "on") || str_ieq(strbuf, "1"))
        g_cfg.vsync_mode = TZ_VSYNC_ON;
    else
        g_cfg.vsync_mode = TZ_VSYNC_AUTO;

    g_cfg.ultrawide_enabled     = GetPrivateProfileIntA("Ultrawide", "Enabled", 1, g_ini_path) != 0;
    g_cfg.width                 = (int)GetPrivateProfileIntA("Ultrawide", "Width", 0, g_ini_path);
    g_cfg.height                = (int)GetPrivateProfileIntA("Ultrawide", "Height", 0, g_ini_path);
    g_cfg.borderless_fullscreen = GetPrivateProfileIntA("Ultrawide", "BorderlessFullscreen", 1, g_ini_path) != 0;
    g_cfg.fov_multiplier        = read_ini_float("Ultrawide", "FOVMultiplier", 1.0f);
    if (g_cfg.fov_multiplier < 0.5f) g_cfg.fov_multiplier = 0.5f;
    if (g_cfg.fov_multiplier > 2.0f) g_cfg.fov_multiplier = 2.0f;

    GetPrivateProfileStringA("Ultrawide", "HudMode", "span", strbuf, sizeof(strbuf), g_ini_path);
    g_cfg.hud_mode = str_ieq(strbuf, "centered") ? TZ_HUD_CENTERED : TZ_HUD_SPAN;

    g_cfg.cutscene_pillarbox = GetPrivateProfileIntA("Ultrawide", "CutscenePillarbox", 1, g_ini_path) != 0;
    g_cfg.movie_pillarbox    = GetPrivateProfileIntA("Ultrawide", "MoviePillarbox", 1, g_ini_path) != 0;
    g_cfg.menu_pillarbox     = GetPrivateProfileIntA("Ultrawide", "MenuPillarbox", 1, g_ini_path) != 0;
    g_cfg.pillarbox_transition_ms = (int)GetPrivateProfileIntA("Ultrawide", "PillarboxTransitionMs", 400, g_ini_path);
    if (g_cfg.pillarbox_transition_ms < 0)  g_cfg.pillarbox_transition_ms = 0;
    if (g_cfg.pillarbox_transition_ms > 4000) g_cfg.pillarbox_transition_ms = 4000;

    g_cfg.shadow_scale       = (int)GetPrivateProfileIntA("Enhancements", "ShadowScale", 2, g_ini_path);
    if (g_cfg.shadow_scale < 1) g_cfg.shadow_scale = 1;
    if (g_cfg.shadow_scale > 4) g_cfg.shadow_scale = 4;

    g_cfg.draw_distance_mult = read_ini_float("Enhancements", "DrawDistanceMultiplier", 2.0f);
    if (g_cfg.draw_distance_mult < 0.5f) g_cfg.draw_distance_mult = 0.5f;
    if (g_cfg.draw_distance_mult > 10.0f) g_cfg.draw_distance_mult = 10.0f;

    g_cfg.force_anisotropy   = (int)GetPrivateProfileIntA("Enhancements", "ForceAnisotropy", 16, g_ini_path);
    if (g_cfg.force_anisotropy < 0) g_cfg.force_anisotropy = 0;
    if (g_cfg.force_anisotropy > 16) g_cfg.force_anisotropy = 16;

    g_cfg.auto_hide_cursor   = GetPrivateProfileIntA("Enhancements", "AutoHideCursor", 1, g_ini_path) != 0;
    g_cfg.skip_splash        = GetPrivateProfileIntA("Enhancements", "SkipSplash", 1, g_ini_path) != 0;

    g_cfg.dualsense_enabled  = GetPrivateProfileIntA("Controller", "DualSenseEnabled", 1, g_ini_path) != 0;
    g_cfg.dualsense_slot     = (int)GetPrivateProfileIntA("Controller", "DualSenseSlot", 0, g_ini_path);
    if (g_cfg.dualsense_slot < 0) g_cfg.dualsense_slot = 0;
    if (g_cfg.dualsense_slot > 3) g_cfg.dualsense_slot = 3;
    g_cfg.touchpad_as_back   = GetPrivateProfileIntA("Controller", "TouchpadAsBack", 0, g_ini_path) != 0;
    g_cfg.auto_select_controller = GetPrivateProfileIntA("Controller", "AutoSelectController", 1, g_ini_path) != 0;
    g_cfg.debug_input        = GetPrivateProfileIntA("Controller", "DebugInput", 0, g_ini_path) != 0;
    g_cfg.dualsense_glyphs   = (int)GetPrivateProfileIntA("Controller", "DualSenseGlyphs", 0, g_ini_path);
    if (g_cfg.dualsense_glyphs < 0) g_cfg.dualsense_glyphs = 0;
    if (g_cfg.dualsense_glyphs > 2) g_cfg.dualsense_glyphs = 2;

    g_cfg.enable_hotkeys     = GetPrivateProfileIntA("General", "EnableHotkeys", 1, g_ini_path) != 0;
    g_cfg.log_to_file        = GetPrivateProfileIntA("General", "LogToFile", 1, g_ini_path) != 0;
    g_cfg.dump_textures      = GetPrivateProfileIntA("General", "DumpTextures", 0, g_ini_path) != 0;

    /* Auto-detect desktop resolution & refresh rate if 0 */
    int dw = 1920, dh = 1080, dhz = 60;
    tz_get_desktop_mode(&dw, &dh, &dhz);
    g_detected_hz = dhz;
    if (g_cfg.width <= 0 || g_cfg.height <= 0)
    {
        g_cfg.width  = dw;
        g_cfg.height = dh;
    }
}

void config_save_fps_mode(TzFpsMode mode)
{
    g_cfg.fps_mode = mode;
    char val[16];
    snprintf(val, sizeof(val), "%d", (int)mode);
    WritePrivateProfileStringA("Framerate", "FPSMode", val, g_ini_path);
}

int config_get_effective_gameplay_fps(void)
{
    switch (g_cfg.fps_mode)
    {
    case TZ_FPS_30:
        return 30;
    case TZ_FPS_60:
        return 60;
    case TZ_FPS_VARIABLE:
        if (g_cfg.variable_fps_cap > 0)
            return g_cfg.variable_fps_cap;
        return (g_detected_hz > 30) ? g_detected_hz : 60;
    default:
        return 30;
    }
}
