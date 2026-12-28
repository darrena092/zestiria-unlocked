#include "common.h"
#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

TzConfig g_cfg;
static char g_ini_path[MAX_PATH] = {0};
static int  g_detected_hz = 60;
static char g_ultrawide_reason[128];

static const char *DEFAULT_INI_CONTENT =
    "; Zestiria Unlocked settings (tz_patch.ini)\r\n"
    "; Delete this file to regenerate defaults.\r\n"
    "\r\n"
    "[Framerate]\r\n"
    "; Frame rate limit: a number (30 = the original game), display (the monitor's refresh rate) or unlimited\r\n"
    "FPSLimit = 60\r\n"
    "; Frame rate limit in real-time cutscenes: 0 = same as gameplay, 30 = as in the original game\r\n"
    "CutsceneFPS = 0\r\n"
    "; VSync override: auto, off, on\r\n"
    "VSync = auto\r\n"
    "; Keep the game at its normal speed at high frame rates (leave this on)\r\n"
    "FixHighFPSLogic = 1\r\n"
    "\r\n"
    "[Ultrawide]\r\n"
    "; auto = on when the display is wider than 16:9, 0 = off, 1 = on\r\n"
    "Enabled = auto\r\n"
    "; 0 = the size of the desktop\r\n"
    "Width = 0\r\n"
    "Height = 0\r\n"
    "BorderlessFullscreen = 1\r\n"
    "; How much the camera sees (1.0 = the game's own view, widened to fit the display)\r\n"
    "FOVMultiplier = 1.0\r\n"
    "; HUD: span = across the whole screen, centered = in the middle 16:9 area\r\n"
    "HudMode = span\r\n"
    "; Show real-time cutscenes and movies in 16:9, with black bars at the sides\r\n"
    "CutscenePillarbox = 1\r\n"
    "MoviePillarbox = 1\r\n"
    "\r\n"
    "[Enhancements]\r\n"
    "; Shadow resolution: 1 (stock), 2 or 4 times\r\n"
    "ShadowScale = 2\r\n"
    "; Draw distance multiplier (1.0 = stock)\r\n"
    "DrawDistanceMultiplier = 2.0\r\n"
    "; Anisotropic filtering: 0 = the game's own setting, up to 16\r\n"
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
    "; Hotkeys: F9 = next frame rate limit, F10 = toggle HUD (Span/Centered), F11 = toggle Cutscene 16:9\r\n"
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

static int clamp_fps(int fps)
{
    return fps < 30 ? 30 : fps > 1000 ? 1000 : fps;
}

bool config_parse_fps_limit(const char *text, int *out_limit)
{
    if (str_ieq(text, "display"))
        *out_limit = TZ_FPS_DISPLAY;
    else if (str_ieq(text, "unlimited"))
        *out_limit = TZ_FPS_UNLIMITED;
    else if (atoi(text) > 0)
        *out_limit = clamp_fps(atoi(text));
    else
        return false;
    return true;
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
    g_cfg.fps_limit             = 60;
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

    char strbuf[64];
    GetPrivateProfileStringA("Framerate", "FPSLimit", "", strbuf, sizeof(strbuf), g_ini_path);
    if (!config_parse_fps_limit(strbuf, &g_cfg.fps_limit))
    {
        /* Files from before FPSLimit: FPSMode 0 = 30, 1 = 60, 2 = VariableFPSCap (0 = display) */
        int mode = (int)GetPrivateProfileIntA("Framerate", "FPSMode", 1, g_ini_path);
        int cap  = (int)GetPrivateProfileIntA("Framerate", "VariableFPSCap", 0, g_ini_path);
        if (mode >= 2)
            g_cfg.fps_limit = cap > 0 ? clamp_fps(cap) : TZ_FPS_DISPLAY;
        else
            g_cfg.fps_limit = mode == 1 ? 60 : 30;
    }

    g_cfg.cutscene_fps       = (int)GetPrivateProfileIntA("Framerate", "CutsceneFPS", 0, g_ini_path);
    if (g_cfg.cutscene_fps < 0) g_cfg.cutscene_fps = 0;
    g_cfg.fix_high_fps_logic = GetPrivateProfileIntA("Framerate", "FixHighFPSLogic", 1, g_ini_path) != 0;

    GetPrivateProfileStringA("Framerate", "VSync", "auto", strbuf, sizeof(strbuf), g_ini_path);
    if (str_ieq(strbuf, "off") || str_ieq(strbuf, "0"))
        g_cfg.vsync_mode = TZ_VSYNC_OFF;
    else if (str_ieq(strbuf, "on") || str_ieq(strbuf, "1"))
        g_cfg.vsync_mode = TZ_VSYNC_ON;
    else
        g_cfg.vsync_mode = TZ_VSYNC_AUTO;

    GetPrivateProfileStringA("Ultrawide", "Enabled", "auto", strbuf, sizeof(strbuf), g_ini_path);
    bool ultrawide_auto = str_ieq(strbuf, "auto");
    char strbuf_enabled[64];
    memcpy(strbuf_enabled, strbuf, sizeof(strbuf_enabled));
    g_cfg.ultrawide_enabled     = !ultrawide_auto && atoi(strbuf) != 0;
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
    if (ultrawide_auto)
    {
        g_cfg.ultrawide_enabled = g_cfg.width * 9 > g_cfg.height * 16 + g_cfg.height / 5;
        if (!g_cfg.ultrawide_enabled)
            g_cfg.borderless_fullscreen = false; /* the game's own display settings, untouched */
    }
    snprintf(g_ultrawide_reason, sizeof(g_ultrawide_reason), "Enabled=%s, display %dx%d: ultrawide %s",
             strbuf_enabled, g_cfg.width, g_cfg.height, g_cfg.ultrawide_enabled ? "on" : "off");
}

void config_format_fps_limit(int limit, char *out, size_t size)
{
    if (limit == TZ_FPS_DISPLAY)
        snprintf(out, size, "display");
    else if (limit == TZ_FPS_UNLIMITED)
        snprintf(out, size, "unlimited");
    else
        snprintf(out, size, "%d", limit);
}

static bool name_is(const char *s, size_t len, const char *name)
{
    while (len && (*s == ' ' || *s == '\t')) { s++; len--; }
    while (len && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r')) len--;
    return len == strlen(name) && _strnicmp(s, name, len) == 0;
}

/* Where to put `key` in the INI text: replaces *out_len bytes at the returned offset. *out_len is 0 when
 * the key has to be added. */
typedef enum { KEY_FOUND, KEY_MISSING, SECTION_MISSING } KeyPlace;

static KeyPlace find_key(const char *text, size_t size, const char *section, const char *key,
                         size_t *out_at, size_t *out_len)
{
    bool in_section = false;
    KeyPlace place = SECTION_MISSING;
    *out_at = size;
    *out_len = 0;
    for (size_t at = 0; at < size; )
    {
        const char *line = text + at;
        const char *eol = memchr(line, '\n', size - at);
        size_t len = eol ? (size_t)(eol - line) : size - at;
        size_t next = at + len + (eol ? 1 : 0);
        const char *eq = memchr(line, '=', len);
        const char *close = line[0] == '[' ? memchr(line, ']', len) : NULL;

        if (close)
        {
            in_section = place == SECTION_MISSING && name_is(line + 1, (size_t)(close - line - 1), section);
            if (in_section)
            {
                place = KEY_MISSING;
                *out_at = next;
            }
        }
        else if (in_section && line[0] != ';' && line[0] != '#' && eq)
        {
            if (name_is(line, (size_t)(eq - line), key))
            {
                size_t from = (size_t)(eq - line) + 1, to = len;
                while (from < to && (line[from] == ' ' || line[from] == '\t')) from++;
                while (to > from && (line[to - 1] == ' ' || line[to - 1] == '\t' || line[to - 1] == '\r')) to--;
                *out_at = at + from;
                *out_len = to - from;
                return KEY_FOUND;
            }
            *out_at = next; /* a new key goes after the section's last one */
        }
        at = next;
    }
    return place;
}

/* WritePrivateProfileString is not used because Wine's reformats the whole file, comments included */
bool config_write_key(const char *section, const char *key, const char *value)
{
    HANDLE f = CreateFileA(g_ini_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    DWORD size = GetFileSize(f, NULL), got = 0;
    char *text = size < 1024 * 1024 ? (char *)HeapAlloc(GetProcessHeap(), 0, size + 1) : NULL;
    bool ok = text && ReadFile(f, text, size, &got, NULL) && got == size;
    CloseHandle(f);

    if (ok)
    {
        size_t at, len;
        KeyPlace place = find_key(text, size, section, key, &at, &len);
        const char *nl = memchr(text, '\r', size) || size == 0 ? "\r\n" : "\n";
        char add[256];
        if (place == KEY_FOUND)
            snprintf(add, sizeof(add), "%s", value);
        else
            snprintf(add, sizeof(add), "%s%s%s%s%s = %s%s", at > 0 && text[at - 1] != '\n' ? nl : "",
                     place == SECTION_MISSING ? "[" : "", place == SECTION_MISSING ? section : "",
                     place == SECTION_MISSING ? (nl[0] == '\r' ? "]\r\n" : "]\n") : "", key, value, nl);

        char tmp[MAX_PATH + 8];
        snprintf(tmp, sizeof(tmp), "%s.tmp", g_ini_path);
        DWORD n1 = 0, n2 = 0, n3 = 0;
        f = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        ok = f != INVALID_HANDLE_VALUE;
        if (ok)
        {
            ok = WriteFile(f, text, (DWORD)at, &n1, NULL) &&
                 WriteFile(f, add, (DWORD)strlen(add), &n2, NULL) &&
                 WriteFile(f, text + at + len, size - (DWORD)(at + len), &n3, NULL) &&
                 n1 + n2 + n3 == size - len + strlen(add);
            CloseHandle(f);
            ok = ok && MoveFileExA(tmp, g_ini_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
            if (!ok)
                DeleteFileA(tmp);
        }
    }
    if (text)
        HeapFree(GetProcessHeap(), 0, text);
    return ok;
}

const char *config_ultrawide_reason(void)
{
    return g_ultrawide_reason;
}

int config_display_hz(void)
{
    return g_detected_hz;
}

int config_gameplay_fps(void)
{
    return g_cfg.fps_limit == TZ_FPS_DISPLAY ? g_detected_hz : g_cfg.fps_limit;
}
