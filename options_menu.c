/*
 * Tales of Zestiria Unified Patch - rows added to the Graphics Settings menu
 */
#include "options_menu.h"
#include "config.h"
#include "fps.h"
#include "ultrawide.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Parameter ids. 2 is CONFIG_PROFILE_PARAMETER_ID_FRAMES_PER_SECOND, which the game defines but leaves
 * without a function; the rest are not game ids and never reach the game's own code. */
#define PARAM_FPS   2
#define PARAM_FIRST 0x545A10
#define PARAM_OPEN  0x545A20 /* the menu opened: forget what was pending */
#define PARAM_RESET 0x545A21 /* the menu's Reset: the patch's defaults */

#define STAR "\xE2\x98\x85" /* U+2605 */

typedef struct {
    const char *label;
    const char *help;           /* one line of the help box */
    const char *section, *key;  /* in tz_patch.ini */
    int         default_value;
    bool        ultrawide_only; /* does nothing on a 16:9 display, so the row is left out there */
    int         num_usual;
    int         usual[9];
} OptionInfo;

static const OptionInfo g_options[OPT_COUNT] = {
    [OPT_FPS_LIMIT] = {
        "Framerate", "The highest frame rate. To go above your monitor's refresh rate, turn VSync off.",
        "Framerate", "FPSLimit", 30, false,
        9, { 30, 60, 90, 120, 144, 165, 240, TZ_FPS_DISPLAY, TZ_FPS_UNLIMITED } },
    [OPT_CUTSCENE_FPS] = {
        "Cutscene framerate", "The highest frame rate in real-time cutscenes. 30 is how they originally ran.",
        "Framerate", "CutsceneFPS", 0, false,
        3, { 0, 30, 60 } },
    [OPT_CUTSCENE_BARS] = {
        "Cutscene bars", "Show real-time cutscenes in 16:9, as they were framed, with black bars at the sides.",
        "Ultrawide", "CutscenePillarbox", 1, true,
        2, { 0, 1 } },
    [OPT_HUD] = {
        "HUD layout", "Spread the HUD across the whole screen, or keep it in the middle 16:9 area.",
        "Ultrawide", "HudMode", TZ_HUD_SPAN, true,
        2, { TZ_HUD_SPAN, TZ_HUD_CENTERED } },
    [OPT_FOV] = {
        "Field of view", "How much the camera sees. 1.0x is the game's own view.",
        "Ultrawide", "FOVMultiplier", 100, true,
        7, { 80, 90, 100, 110, 120, 130, 140 } },
    [OPT_PROMPTS] = {
        "Button prompts", "Auto follows the controller you are using.",
        "Controller", "DualSenseGlyphs", 0, false,
        3, { 0, 1, 2 } },
};

static int  g_saved[OPT_COUNT];   /* what the INI holds */
static int  g_pending[OPT_COUNT]; /* what the menu shows, where touched */
static bool g_touched[OPT_COUNT];

static int live_value(TzOption opt)
{
    switch (opt)
    {
    case OPT_FPS_LIMIT:     return g_cfg.fps_limit;
    case OPT_CUTSCENE_FPS:  return g_cfg.cutscene_fps;
    case OPT_CUTSCENE_BARS: return g_cfg.cutscene_pillarbox;
    case OPT_HUD:           return (int)g_cfg.hud_mode;
    case OPT_FOV:           return (int)(g_cfg.fov_multiplier * 100.0f + 0.5f);
    case OPT_PROMPTS:       return g_cfg.dualsense_glyphs;
    default:                return 0;
    }
}

static void apply_value(TzOption opt, int value)
{
    switch (opt)
    {
    case OPT_FPS_LIMIT:
        fps_set_limit(value);
        break;
    case OPT_CUTSCENE_FPS:
        g_cfg.cutscene_fps = value;
        break;
    case OPT_CUTSCENE_BARS:
        g_cfg.cutscene_pillarbox = value != 0;
        break;
    case OPT_HUD:
        ultrawide_set_hud_mode((TzHudMode)value);
        break;
    case OPT_FOV:
        g_cfg.fov_multiplier = (float)value / 100.0f;
        break;
    case OPT_PROMPTS:
        g_cfg.dualsense_glyphs = value;
        break;
    default:
        break;
    }
}

/* 1.0, 1.1, 1.15 */
static void format_fov(int percent, char *out, size_t size)
{
    if (percent % 10)
        snprintf(out, size, "%d.%02d", percent / 100, percent % 100);
    else
        snprintf(out, size, "%d.%d", percent / 100, percent / 10 % 10);
}

static void value_name(TzOption opt, int value, char *out, size_t size)
{
    static const char *const prompts[] = { "Auto", "Xbox", "PlayStation" };
    char fov[16];
    switch (opt)
    {
    case OPT_FPS_LIMIT:
        fps_limit_name(value, out, size);
        break;
    case OPT_CUTSCENE_FPS:
        if (value > 0)
            snprintf(out, size, "%d FPS", value);
        else
            snprintf(out, size, "Match gameplay");
        break;
    case OPT_CUTSCENE_BARS:
        snprintf(out, size, "%s", value ? "On" : "Off");
        break;
    case OPT_HUD:
        snprintf(out, size, "%s", value == TZ_HUD_CENTERED ? "Centered" : "Span");
        break;
    case OPT_FOV:
        format_fov(value, fov, sizeof(fov));
        snprintf(out, size, "%sx", fov);
        break;
    case OPT_PROMPTS:
        snprintf(out, size, "%s", prompts[value >= 0 && value <= 2 ? value : 0]);
        break;
    default:
        out[0] = '\0';
    }
}

static void save_value(TzOption opt, int value)
{
    char text[32];
    if (opt == OPT_FPS_LIMIT)
        config_format_fps_limit(value, text, sizeof(text));
    else if (opt == OPT_HUD)
        snprintf(text, sizeof(text), "%s", value == TZ_HUD_CENTERED ? "centered" : "span");
    else if (opt == OPT_FOV)
        format_fov(value, text, sizeof(text));
    else
        snprintf(text, sizeof(text), "%d", value);

    bool ok = config_write_key(g_options[opt].section, g_options[opt].key, text);
    tz_log("options: %s=%s %s", g_options[opt].key, text, ok ? "saved" : "could NOT be saved");
    if (ok)
        g_saved[opt] = value;
}

void options_menu_init(void)
{
    for (int i = 0; i < OPT_COUNT; i++)
        g_saved[i] = live_value((TzOption)i);
}

/* Put `value` where it belongs by size; the special values at the end of the frame rate list stay there */
static int insert_choice(int *list, int n, int value)
{
    int at = 0;
    for (int i = 0; i < n; i++)
        if (list[i] == value)
            return n;
    while (at < n && list[at] < value && (at == 0 || list[at] > 0))
        at++;
    memmove(&list[at + 1], &list[at], (size_t)(n - at) * sizeof(list[0]));
    list[at] = value;
    return n + 1;
}

int options_menu_choices(TzOption opt, int out[TZ_MAX_CHOICES])
{
    int n = g_options[opt].num_usual;
    memcpy(out, g_options[opt].usual, (size_t)n * sizeof(out[0]));
    n = insert_choice(out, n, g_saved[opt]);
    return insert_choice(out, n, live_value(opt));
}

static int param_id(TzOption opt)
{
    return opt == OPT_FPS_LIMIT ? PARAM_FPS : PARAM_FIRST + (int)opt;
}

static int find_option(int id)
{
    for (int i = 0; i < OPT_COUNT; i++)
        if (param_id((TzOption)i) == id)
            return i;
    return -1;
}

bool options_menu_get(int id, int *out_value)
{
    int i = find_option(id);
    if (i < 0)
        return false;
    *out_value = g_touched[i] ? g_pending[i] : live_value((TzOption)i);
    return true;
}

bool options_menu_set(int id, int value)
{
    if (id == PARAM_OPEN || id == PARAM_RESET)
    {
        for (int i = 0; i < OPT_COUNT; i++)
        {
            g_touched[i] = id == PARAM_RESET;
            g_pending[i] = g_options[i].default_value;
        }
        return true;
    }

    int i = find_option(id);
    if (i < 0)
        return false;
    g_pending[i] = value;
    g_touched[i] = true;
    return true;
}

void options_menu_commit(void)
{
    for (int i = 0; i < OPT_COUNT; i++)
    {
        TzOption opt = (TzOption)i;
        if (g_touched[i] && g_pending[i] != live_value(opt))
            apply_value(opt, g_pending[i]);
        g_touched[i] = false;
        if (live_value(opt) != g_saved[i])
            save_value(opt, live_value(opt));
    }
}

void options_menu_live_changed(TzOption opt, bool saved)
{
    g_touched[opt] = false;
    if (saved)
        save_value(opt, live_value(opt));
}

static bool append(char *buf, size_t size, size_t *pos, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *pos, size - *pos, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= size - *pos)
        return false;
    *pos += (size_t)n;
    return true;
}

bool options_menu_build_lua(char *buf, size_t size)
{
    size_t pos = 0;
    bool ok = append(buf, size, &pos, "_tz_orig()\nlocal rows = {\n");

    for (int i = 0; i < OPT_COUNT; i++)
    {
        const OptionInfo *o = &g_options[i];
        if (o->ultrawide_only && !ultrawide_is_wide())
            continue;
        ok = ok && append(buf, size, &pos,
                          "  { key = 'TZ_%d', id = %d, at = %s, name = \"" STAR " %s\",\n"
                          "    help = \"%s\\n" STAR " Added by the patch.\",\n    values = { ",
                          i, param_id((TzOption)i), i == OPT_FPS_LIMIT ? "3" : "nil", o->label, o->help);
        int choices[TZ_MAX_CHOICES];
        int n = options_menu_choices((TzOption)i, choices);
        for (int k = 0; k < n; k++)
        {
            char name[32];
            value_name((TzOption)i, choices[k], name, sizeof(name));
            ok = ok && append(buf, size, &pos, "{ %d, \"%s\" }, ", choices[k], name);
        }
        ok = ok && append(buf, size, &pos, "} },\n");
    }

    /* The menu object describes itself with these functions, each returning a table by parameter or value
     * name. Add ours to every one of them. */
    static const char tail[] =
        "}\n"
        "local C = MenuGraphicsSettingsCommon\n"
        "if C and C.new then\n"
        "  local new = C.new\n"
        "  C.new = function(...)\n"
        "    local o = new(...)\n"
        "    local function extend(name, add)\n"
        "      local get = o[name]\n"
        "      o[name] = function(...)\n"
        "        local t = get(...)\n"
        "        for _, r in ipairs(rows) do add(t, r) end\n"
        "        return t\n"
        "      end\n"
        "    end\n"
        "    extend('GetParameterOrderDefine', function(t, r) table.insert(t, r.at or #t + 1, r.key) end)\n"
        "    extend('GetParameterConstDefine', function(t, r) t[r.key] = r.id end)\n"
        "    extend('GetParameterNameDefine', function(t, r) t[r.key] = r.name end)\n"
        "    extend('GetParameterExplanationDefine', function(t, r) t[r.key] = r.help end)\n"
        "    extend('GetProfileOrderDefine', function(t, r)\n"
        "      t[r.key] = {}\n"
        "      for i in ipairs(r.values) do t[r.key][i] = r.key .. '_' .. i end\n"
        "    end)\n"
        "    extend('GetProfileConstDefine', function(t, r)\n"
        "      for i, v in ipairs(r.values) do t[r.key .. '_' .. i] = v[1] end\n"
        "    end)\n"
        "    extend('GetProfileNameDefine', function(t, r)\n"
        "      for i, v in ipairs(r.values) do t[r.key .. '_' .. i] = v[2] end\n"
        "    end)\n"
        "    local status, reset = o.GetAllStatus, o.ResetGraphicsSettings\n"
        "    o.GetAllStatus = function(...)\n"
        "      TO12.SetConfigProfileInt(0, %d, 0, 0)\n"
        "      return status(...)\n"
        "    end\n"
        "    o.ResetGraphicsSettings = function(...)\n"
        "      reset(...)\n"
        "      TO12.SetConfigProfileInt(0, %d, 0, 0)\n"
        "    end\n"
        "    return o\n"
        "  end\n"
        "end\n";
    return ok && append(buf, size, &pos, tail, PARAM_OPEN, PARAM_RESET);
}
