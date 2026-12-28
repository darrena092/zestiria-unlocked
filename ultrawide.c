/*
 * Zestiria Unlocked - Ultrawide, HUD, Cutscene Pillarbox, D3D9 & Bink Hooks
 *
 * Verified binary hook points:
 *  - 0x00959190: MatrixPerspectiveFov(out, fovY, aspect, nearZ, farZ) -> Hor+ 3D & 16:9 cutscene drop
 *  - 0x00959260: MatrixOrtho(out, left, right, bottom, top, nearZ, farZ) -> 1:1 unstretched 2D HUD & 16:9 Bink
 *  - 0x00d578f4..0x00d57920: UI virtual canvas constants (SCREEN_WIDTH/LEFT/RIGHT, SAFE_SCREEN_*)
 *  - 0x004eca40 / 0x02140ad8..0x02140af1: resolution_X, resolution_Y, vsync, fullscreen
 *  - 0x0095c0a0: takes the display settings the game starts with
 *  - 0x00542560: reads TOZ.cfg; 0x005427a0 writes it
 *
 * The resolution is the one chosen in the game's Graphics Settings (its list has every mode of the display).
 * Everything for wide screens follows the back buffer: at 16:9 and narrower the picture is the stock one.
 *  - 0x01029468: live IDirect3DDevice9* (hooked via vtable without touching DXVK's d3d9.dll!)
 *      * Reset (slot 16): VSync override
 *      * Present (slot 17): runtime hotkeys & cursor auto-hide
 *      * EndScene (slot 42): solid black pillarbox bar clears (with full viewport & scissor disabled)
 *      * Clear (slot 43): ensure full-screen clears aren't clipped to narrowed cutscene viewport
 *      * SetViewport (slot 47) & SetScissorRect (slot 75): 16:9 cutscene pillarbox ONLY on backbuffer
 *      * SetTexture (slot 65): PlayStation button prompts (glyphs.c)
 *      * SetSamplerState (slot 69): forced 16x Anisotropic Filtering (skipped during Bink movies)
 *  - bink2w32.dll: _BinkOpen@8 / _BinkClose@4 for pre-rendered movie detection
 */
#include "ultrawide.h"
#include "autotest.h"
#include "config.h"
#include "fps.h"
#include "glyphs.h"
#include "memory.h"
#include "options_menu.h"
#include "pad_scheme.h"
#include "title_menu.h"

#include <math.h>
#include <string.h>

#define ASPECT_16_9 (16.0f / 9.0f)

/* Minimal D3D9 structs/constants so we don't depend on legacy d3d9 headers */
typedef struct {
    DWORD X;
    DWORD Y;
    DWORD Width;
    DWORD Height;
    float MinZ;
    float MaxZ;
} TZ_D3DVIEWPORT9;

typedef struct {
    LONG x1;
    LONG y1;
    LONG x2;
    LONG y2;
} TZ_D3DRECT;

typedef struct {
    UINT  BackBufferWidth;
    UINT  BackBufferHeight;
    DWORD BackBufferFormat;
    UINT  BackBufferCount;
    DWORD MultiSampleType;
    DWORD MultiSampleQuality;
    DWORD SwapEffect;
    HWND  hDeviceWindow;
    BOOL  Windowed;
    BOOL  EnableAutoDepthStencil;
    DWORD AutoDepthStencilFormat;
    DWORD Flags;
    UINT  FullScreen_RefreshRateInHz;
    UINT  PresentationInterval;
} TZ_D3DPRESENT_PARAMETERS;

#define TZ_D3DCLEAR_TARGET           0x00000001u
#define TZ_D3DPRESENT_INTERVAL_ONE   0x00000001u
#define TZ_D3DPRESENT_INTERVAL_IMMED 0x80000000u
#define TZ_D3DRS_SCISSORTESTENABLE   174u
#define TZ_D3DSAMP_MINFILTER         6u
#define TZ_D3DSAMP_MAXANISOTROPY     10u
#define TZ_D3DTEXF_LINEAR            2u
#define TZ_D3DTEXF_ANISOTROPIC       3u

typedef ULONG   (STDMETHODCALLTYPE *PFN_IUnknown_Release)(void *obj);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D9_Reset)(void *dev, TZ_D3DPRESENT_PARAMETERS *pp);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D9_Present)(void *dev, const RECT *src, const RECT *dst, HWND wnd, const RGNDATA *rgn);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D9_GetBackBuffer)(void *dev, UINT swapChain, UINT idx, DWORD type, void **ppSurface);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D9_GetRenderTarget)(void *dev, DWORD idx, void **ppSurface);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D9_SetTexture)(void *dev, DWORD stage, void *tex);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D9_EndScene)(void *dev);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D9_Clear)(void *dev, DWORD count, const TZ_D3DRECT *rects, DWORD flags, DWORD color, float z, DWORD stencil);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D9_SetViewport)(void *dev, const TZ_D3DVIEWPORT9 *vp);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D9_GetViewport)(void *dev, TZ_D3DVIEWPORT9 *vp);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D9_SetRenderState)(void *dev, DWORD state, DWORD value);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D9_GetRenderState)(void *dev, DWORD state, DWORD *pValue);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D9_SetSamplerState)(void *dev, DWORD sampler, DWORD type, DWORD value);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D9_SetScissorRect)(void *dev, const RECT *rect);

typedef void (__cdecl *PFN_MatrixPerspectiveFov)(void *out, float fovY, float aspect, float nearZ, float farZ);
typedef void (__cdecl *PFN_MatrixOrtho)(void *out, float left, float right, float bottom, float top, float nearZ, float farZ);
typedef void (__cdecl *PFN_ApplyGraphicsSettings)(void);
typedef void (__cdecl *PFN_ReadGameConfig)(void);
typedef void (__cdecl *PFN_StartDisplay)(void *params);
typedef void (__attribute__((thiscall)) *PFN_UpdateActionPanel)(uint8_t *panel);
typedef void (__stdcall *PFN_RenderNaviMap)(void *navi_map, void *params);

typedef void * (WINAPI *PFN_BinkOpen)(const char *name, uint32_t flags);
typedef void   (WINAPI *PFN_BinkClose)(void *bink);

static PFN_MatrixPerspectiveFov  g_orig_persp_fov      = NULL;
static PFN_MatrixOrtho           g_orig_ortho          = NULL;
static PFN_ApplyGraphicsSettings g_orig_apply_gfx      = NULL;
static PFN_RenderNaviMap         g_orig_render_navimap = NULL;
static PFN_UpdateActionPanel     g_orig_update_action_panel = NULL;
static PFN_ReadGameConfig        g_orig_read_config    = NULL;
static PFN_StartDisplay          g_orig_start_display  = NULL;

static PFN_D3D9_Reset            g_orig_reset       = NULL;
static PFN_D3D9_Present          g_orig_present     = NULL;
static PFN_D3D9_EndScene         g_orig_end_scene   = NULL;
static PFN_D3D9_SetTexture       g_orig_set_tex     = NULL;
static PFN_D3D9_Clear            g_orig_clear       = NULL;
static PFN_D3D9_SetViewport      g_orig_set_vp      = NULL;
static PFN_D3D9_SetSamplerState  g_orig_set_samp    = NULL;
static PFN_D3D9_SetScissorRect   g_orig_set_scissor = NULL;

static PFN_BinkOpen              g_orig_bink_open   = NULL;
static PFN_BinkClose             g_orig_bink_close  = NULL;

/* Rebased game addresses */
static void     **g_d3d_device_ptr  = NULL; /* 0x01029468 */
static uint32_t  *g_bb_width_ptr    = NULL; /* 0x01029424 */
static uint32_t  *g_bb_height_ptr   = NULL; /* 0x01029420 */
static uint32_t  *g_res_x_ptr       = NULL; /* 0x02140ad8 */
static uint32_t  *g_res_y_ptr       = NULL; /* 0x02140adc */
static uint32_t  *g_refresh_ptr     = NULL; /* 0x02140ae0 */
static uint8_t   *g_vsync_ptr       = NULL; /* 0x02140af0 */
static uint8_t   *g_fullscreen_ptr  = NULL; /* 0x02140af1 */
static int32_t          *g_ui_bounds       = NULL; /* 0x00d578f4 (12 ints) */
static float            *g_overlay_width   = NULL; /* 0x00e61bf4 (1280.0f full-screen overlay/dimmer width) */
static float            *g_fade_width      = NULL; /* 0x0213cb6c (1280.0f TO12::Fade quad width) */
static volatile uint8_t *g_game_state      = NULL; /* 0x02130308 (TO12::EGameState bool array) */

/* Verified TO12::EGameState indices (base 0x02130308, registered at 0x00745dbf) */
#define TZ_GS_LOGO         0   /* 0x02130308: Boot logos & audio language select */
#define TZ_GS_TITLE        1   /* 0x02130309: Title Screen & Title sub-menus */
#define TZ_GS_OP_MOVIE     2   /* 0x0213030a: Opening movie */
#define TZ_GS_GAME         3   /* 0x0213030b: In-game active */
#define TZ_GS_PAUSE        4   /* 0x0213030c: In-game Pause menu (transparent 21:9 overlay) */
#define TZ_GS_NOW_LOADING  6   /* 0x0213030e: Loading screen */
#define TZ_GS_DEMO         7   /* 0x0213030f: Controls modal (with PAUSE) / demo */
#define TZ_GS_MENU         8   /* 0x02130310: Camp / Save / Load / System / Shop / Equip / Library */
#define TZ_GS_BATTLE       10  /* 0x02130312: 3D Battle */
#define TZ_GS_BATTLE_PAUSE 11  /* 0x02130313: Battle Pause (transparent 21:9 overlay) */
#define TZ_GS_BATTLE_MENU  13  /* 0x02130315: Battle Menu */
#define TZ_GS_EVENT        20  /* 0x0213031c: In-engine cutscene */
#define TZ_GS_MOVIE        33  /* 0x02130329: Pre-rendered movie */
#define TZ_GS_AREA_MAP     36  /* 0x0213032c: Full-screen Area Map (scaled natively to 21:9) */

/* Dynamic float targets for redirected UI/overlay instructions (never mutate .rdata!) */
static float g_areamap_aspect = 0.0f; /* 0 = the game's own */
static float g_areamap_left_x = -642.0f;
static float g_pause_legend_x = -544.0f;
static float g_crossfade_scale_x = 1.0f;
static const float g_pause_dimmer_width = 2560.0f; /* 32:9; what is off screen is not drawn */

/*
 * Naked stub replacing `fstp dword [esp + 0x9c]` (7 bytes at 0x006711FD) inside RenderNaviMap.
 * When rendering the full-screen Area Map (aspect > 1.5, i.e. 16:9, NOT the 1.0 circular minimap),
 * overrides the map aspect with g_areamap_aspect (e.g. 21:9, none at 16:9) so BOTH the map ortho camera
 * (0x0067136A) and the display quad width (0x00671D23) expand natively to 21:9 at 1:1 ratio!
 */
__attribute__((naked)) static void navimap_aspect_stub(void)
{
    __asm__ __volatile__(
        "fstps 0xa0(%%esp)\n\t"
        "cmpl $0, %[asp]\n\t"
        "je 1f\n\t"
        "cmpl $0x3fc00000, 0xa0(%%esp)\n\t"
        "jle 1f\n\t"
        "push %%eax\n\t"
        "movl %[asp], %%eax\n\t"
        "movl %%eax, 0xa4(%%esp)\n\t"
        "pop %%eax\n\t"
        "1:\n\t"
        "ret\n\t"
        :
        : [asp] "m" (g_areamap_aspect)
    );
}

static volatile LONG g_active_bink_movies = 0;
static bool          g_d3d_hooked         = false;
static bool          g_bink_hooked        = false;

/*
 * Whether to show 16:9. The main thread builds each frame (camera and UI matrices) and queues commands
 * that the render thread draws up to two frames later, so each side has its own copy, and changes reach
 * the render thread through that queue. Reading one copy from both sides left two frames with the wrong
 * shape at each end of a cutscene.
 */
static bool g_pb_cutscene = false;   /* main thread: 16:9 projection and ortho (in-engine cutscene) */
static bool g_draw_cutscene = false; /* render thread: 16:9 viewport */
static bool g_draw_bars     = false; /* render thread: black side bars (cutscene, movie or menu) */

/* Auto-hide cursor state */
static POINT  g_last_cursor_pos = { -1, -1 };
static DWORD  g_last_cursor_move_tick = 0;
static bool   g_cursor_hidden = false;

/* Hotkey edge-trigger state */
static bool g_key_f9_down  = false;
static bool g_key_f10_down = false;
static bool g_key_f11_down = false;

static uint32_t g_start_w = 0, g_start_h = 0; /* until there is a back buffer */

static float get_active_aspect(uint32_t *out_w, uint32_t *out_h)
{
    uint32_t w = (g_bb_width_ptr  && *g_bb_width_ptr  > 0) ? *g_bb_width_ptr  : g_start_w;
    uint32_t h = (g_bb_height_ptr && *g_bb_height_ptr > 0) ? *g_bb_height_ptr : g_start_h;
    if (w == 0) w = 1920;
    if (h == 0) h = 1080;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return (float)w / (float)h;
}

static bool is_wide_size(uint32_t w, uint32_t h)
{
    return h > 0 && (float)w / (float)h > ASPECT_16_9 + 0.02f;
}

bool ultrawide_is_wide(void)
{
    uint32_t w, h;
    get_active_aspect(&w, &h);
    return g_cfg.ultrawide_enabled && is_wide_size(w, h);
}

/* Width and Height in the INI, for people who need a resolution the game does not list */
static bool has_custom_resolution(void)
{
    return g_cfg.width > 0 && g_cfg.height > 0;
}

/*
 * The game shows a window of the desktop's size without a border. That replaces exclusive fullscreen at
 * the display's own ultrawide resolution; at any other resolution its Fullscreen setting applies.
 * Not while the game is already in exclusive fullscreen: under Proton it hangs when it goes from a
 * borderless window to exclusive fullscreen and back. It is borderless again from the next start.
 */
static bool want_borderless(uint32_t w, uint32_t h)
{
    int desktop_w, desktop_h;
    config_desktop_size(&desktop_w, &desktop_h);
    return g_cfg.borderless_fullscreen && g_cfg.ultrawide_enabled && is_wide_size(w, h) &&
           w == (uint32_t)desktop_w && h == (uint32_t)desktop_h;
}

/* The game picks the 60 Hz version of a mode when there is one, which would cap the frame rate in exclusive
 * fullscreen. Use the display's own rate if it has the mode at that rate. */
static bool has_mode(uint32_t w, uint32_t h, uint32_t hz)
{
    DEVMODEA dm;
    memset(&dm, 0, sizeof(dm));
    dm.dmSize = sizeof(dm);
    for (DWORD i = 0; EnumDisplaySettingsA(NULL, i, &dm); i++)
    {
        if (dm.dmPelsWidth == w && dm.dmPelsHeight == h && dm.dmDisplayFrequency == hz)
            return true;
    }
    return false;
}

static void adjust_display_settings(uint32_t *w, uint32_t *h, uint32_t *hz, uint8_t *vsync, uint8_t *fullscreen,
                                    bool in_exclusive_fullscreen)
{
    if (has_custom_resolution())
    {
        *w = (uint32_t)g_cfg.width;
        *h = (uint32_t)g_cfg.height;
    }
    if (!in_exclusive_fullscreen && want_borderless(*w, *h))
        *fullscreen = 0;
    if (has_mode(*w, *h, (uint32_t)config_display_hz()))
        *hz = (uint32_t)config_display_hz();
    if (g_cfg.vsync_mode == TZ_VSYNC_OFF)
        *vsync = 0;
    else if (g_cfg.vsync_mode == TZ_VSYNC_ON)
        *vsync = 1;
}

static bool is_bink_movie_active(void)
{
    return g_active_bink_movies > 0;
}

/*
 * Viewport pillarboxing is used ONLY for 3D in-engine cutscenes.
 * Pre-rendered Bink movies render a 1280x720 quad through the 2D ortho camera,
 * which hook_matrix_ortho already maps to exact centered 16:9 (2560x1440 on 3440x1440)!
 */
bool ultrawide_is_pillarbox_active(void)
{
    if (!ultrawide_is_wide())
        return false;

    if (g_cfg.cutscene_pillarbox && fps_is_in_cutscene() && !is_bink_movie_active())
        return true;

    return false;
}

/*
 * Side-bar blackout ONLY for full-screen 16:9 takeover screens/menus whose artwork
 * replaces the game world (Boot logos, Audio Language Select, Title Screen,
 * Graphics/Controls/Load/Save, In-Game Camp/Shop/Equip/Library, Battle Menu).
 *
 * Transparent overlays over the live 21:9 game screen (In-Game Pause, Controls overlay,
 * Battle Pause, Area Map, Screen Fades) are NOT pillarboxed — instead their full-screen
 * dimmer/backdrop quads are widened to full 21:9 via 0x00e61bf4 / 0x0213cb6c!
 */
bool ultrawide_is_menu_pillarbox_active(void)
{
    if (!g_game_state || !ultrawide_is_wide())
        return false;

    if (g_game_state[TZ_GS_LOGO] ||
        g_game_state[TZ_GS_TITLE] ||
        g_game_state[TZ_GS_MENU] ||
        g_game_state[TZ_GS_BATTLE_MENU] ||
        (g_game_state[TZ_GS_PAUSE] && g_game_state[TZ_GS_DEMO]))
        return true;

    /* Pre-game boot/transitions before gameplay or battle is active */
    if (!g_game_state[TZ_GS_GAME] && !g_game_state[TZ_GS_BATTLE])
        return true;

    return false;
}

#define DRAW_CUTSCENE 1u
#define DRAW_BARS     2u

static void __cdecl set_draw_state(uint32_t state)
{
    g_draw_cutscene = (state & DRAW_CUTSCENE) != 0;
    g_draw_bars     = (state & DRAW_BARS) != 0;
}

/*
 * Queue set_draw_state(state) in the command stream at 0x0214506c {write position, chunk end, chunk list}.
 * The game's helper at 0x00622920 (EAX = stream) appends a command {0x00997ab0, function, argument} for
 * its blend mode setter and takes care of full chunks; the function is then replaced with ours.
 */
static bool queue_draw_state(uint32_t state)
{
    uint32_t *stream = (uint32_t *)mem_rebase(0x0214506cu);
    uint32_t  helper = (uint32_t)mem_rebase(0x00622920u);
    uint32_t  blend_setter = (uint32_t)mem_rebase(0x00622980u);
    static const uint8_t helper_sig[8] = { 0x55, 0x8B, 0xEC, 0x53, 0x56, 0x8B, 0xF0, 0x8B };

    if (!g_d3d_hooked || !stream[2] || memcmp((void *)(uintptr_t)helper, helper_sig, 8) != 0)
        return false;

    uint32_t eax = (uint32_t)(uintptr_t)stream;
    __asm__ __volatile__(
        "pushl %[arg]\n\t"
        "call *%[fn]\n\t" /* pops its argument */
        : "+a"(eax)
        : [arg] "r"(0u), [fn] "r"(helper)
        : "ecx", "edx", "memory", "cc");

    uint32_t *cmd = (uint32_t *)(uintptr_t)(stream[0] - 12u);
    if (cmd[1] != blend_setter)
        return false;
    cmd[2] = state;
    cmd[1] = (uint32_t)(uintptr_t)set_draw_state;
    return true;
}

/* Main thread, before anything of the frame is built */
static void update_pillarbox_state(void)
{
    static uint32_t s_sent = 0;

    g_pb_cutscene = ultrawide_is_pillarbox_active();
    bool bars = g_pb_cutscene ||
                (ultrawide_is_wide() && g_cfg.movie_pillarbox && is_bink_movie_active()) ||
                ultrawide_is_menu_pillarbox_active();

    uint32_t state = (g_pb_cutscene ? DRAW_CUTSCENE : 0u) | (bars ? DRAW_BARS : 0u);
    if (state != s_sent)
    {
        if (!queue_draw_state(state))
            set_draw_state(state); /* nothing is being drawn yet */
        s_sent = state;
    }
}

static void apply_ui_bounds_for_hud_mode(void)
{
    if (!g_ui_bounds)
        return;

    float aspect = get_active_aspect(NULL, NULL);
    bool is_uw = ultrawide_is_wide();
    int32_t virt_w = 1280;

    if (is_uw && g_cfg.hud_mode == TZ_HUD_SPAN)
    {
        virt_w = (int32_t)(720.0f * aspect + 0.5f);
        virt_w &= ~1;
    }

    int32_t half_w = virt_w / 2;
    int32_t safe_margin = 96; /* Stock margin: 640 - 544 = 96 */
    int32_t safe_half_w = half_w - safe_margin;
    if (safe_half_w < 544)
        safe_half_w = 544;

    g_ui_bounds[0]  = virt_w;
    g_ui_bounds[4]  = -half_w;
    g_ui_bounds[5]  =  half_w;
    g_ui_bounds[6]  = safe_half_w * 2;
    g_ui_bounds[10] = -safe_half_w;
    g_ui_bounds[11] =  safe_half_w;

    /* Widen full-screen transparent overlays (Pause dimmer, Area Map backdrop, Screen Fades)
     * and native 21:9 Area Map / Pause Legend alignment to match the ultrawide canvas. */
    float full_w = is_uw ? (720.0f * aspect) : 1280.0f;
    if (g_overlay_width)
        *g_overlay_width = full_w;
    if (g_fade_width)
        *g_fade_width = full_w;

    g_areamap_aspect = is_uw ? aspect : 0.0f;
    g_areamap_left_x = is_uw ? (-0.5f * full_w - 2.0f) : -642.0f;
    g_pause_legend_x = (is_uw && g_cfg.hud_mode == TZ_HUD_SPAN) ? (float)(-safe_half_w) : -544.0f;

    tz_log("ultrawide: UI virtual bounds updated -> width=%d (left=%d, right=%d, safe=%d..%d, overlay_w=%.1f)",
           virt_w, -half_w, half_w, -safe_half_w, safe_half_w, full_w);
}

/* Main thread, before anything of the frame is built: switch everything over when the resolution changes */
static void follow_resolution(void)
{
    static uint32_t s_w = 0, s_h = 0;

    if (g_bb_width_ptr && g_bb_height_ptr && *g_bb_width_ptr > 0 && *g_bb_height_ptr > 0 &&
        (*g_bb_width_ptr != s_w || *g_bb_height_ptr != s_h))
    {
        s_w = *g_bb_width_ptr;
        s_h = *g_bb_height_ptr;
        tz_log("ultrawide: resolution %ux%u, ultrawide %s", s_w, s_h, ultrawide_is_wide() ? "on" : "off");
        apply_ui_bounds_for_hud_mode();
    }

    /* The game's scale from pixels to its 1280x720 canvas; a wide canvas is not squeezed sideways */
    g_crossfade_scale_x = *(float *)mem_rebase(ultrawide_is_wide() ? 0x02131f18u : 0x02131f14u);
}

void ultrawide_set_hud_mode(TzHudMode mode)
{
    g_cfg.hud_mode = mode;
    apply_ui_bounds_for_hud_mode();
    tz_log("ultrawide: HUD mode -> %s", mode == TZ_HUD_SPAN ? "span" : "centered");
}

static void toggle_hud_mode(void)
{
    ultrawide_set_hud_mode(g_cfg.hud_mode == TZ_HUD_SPAN ? TZ_HUD_CENTERED : TZ_HUD_SPAN);
    options_menu_live_changed(OPT_HUD, false);
}

static void toggle_cutscene_pillarbox(void)
{
    g_cfg.cutscene_pillarbox = !g_cfg.cutscene_pillarbox;
    options_menu_live_changed(OPT_CUTSCENE_BARS, false);
    tz_log("ultrawide: CutscenePillarbox -> %d", (int)g_cfg.cutscene_pillarbox);
}

/*
 * Hook for MatrixPerspectiveFov (0x00959190):
 * True Hor+ ultrawide during gameplay, automatic 16:9 during cutscenes/movies.
 */
static void __cdecl hook_matrix_perspective_fov(void *out, float fovY, float aspect, float nearZ, float farZ)
{
    if (fabsf(aspect - ASPECT_16_9) < 0.05f && ultrawide_is_wide())
    {
        bool wide = !g_pb_cutscene && !(g_cfg.movie_pillarbox && is_bink_movie_active());
        aspect = wide ? get_active_aspect(NULL, NULL) : ASPECT_16_9;
        if (wide && g_cfg.fov_multiplier != 1.0f)
        {
            fovY *= g_cfg.fov_multiplier;
            if (fovY < 0.1f) fovY = 0.1f;
            if (fovY > 2.6f) fovY = 2.6f;
        }
    }

    g_orig_persp_fov(out, fovY, aspect, nearZ, farZ);
}

/*
 * Hook for MatrixOrtho (0x00959260):
 * Expands 1280x720 virtual 2D ortho projections horizontally by (actualAspect / 16:9)
 * so 2D UI, HUD, and 1280x720 Bink movies render at crisp 1:1 unstretched aspect ratio.
 * Note: During 3D cutscenes (when SetViewport already narrows the backbuffer to 16:9),
 * we leave 16:9 ortho untouched so cutscene subtitles stay aligned inside the 16:9 frame.
 */
static void __cdecl hook_matrix_ortho(void *out, float left, float right, float bottom, float top, float nearZ, float farZ)
{
    if (!g_pb_cutscene && ultrawide_is_wide() &&
        fabsf(fabsf(right - left) - 1280.0f) < 4.0f && fabsf(fabsf(top - bottom) - 720.0f) < 4.0f)
    {
        float mid  = 0.5f * (left + right);
        float half = 0.5f * (right - left) * (get_active_aspect(NULL, NULL) / ASPECT_16_9);
        left  = mid - half;
        right = mid + half;
    }

    g_orig_ortho(out, left, right, bottom, top, nearZ, farZ);
}

/* How far the field map moves from its 16:9 place to the left edge of the screen */
static float field_map_shift(void)
{
    if (!ultrawide_is_wide() || g_cfg.hud_mode != TZ_HUD_SPAN ||
        ultrawide_is_pillarbox_active() || ultrawide_is_menu_pillarbox_active())
        return 0.0f;
    return (720.0f * get_active_aspect(NULL, NULL) - 1280.0f) * 0.5f;
}

static void __stdcall hook_render_navimap(void *navi_map, void *params)
{
    if (!params)
    {
        g_orig_render_navimap(navi_map, params);
        return;
    }

    float *px = (float *)((uint8_t *)params + 0x10);
    float orig_x = *px;
    if (orig_x < -100.0f) /* the field's map at the left, not the full-screen one */
        *px = orig_x - field_map_shift();
    g_orig_render_navimap(navi_map, params);
    *px = orig_x;
}

/* The map actions under the field map. The panel has a matrix of its own; +0xc0 is the x of its place. */
static void __attribute__((thiscall)) hook_update_action_panel(uint8_t *panel)
{
    uint8_t *impl = *(uint8_t **)(panel + 0x10);
    *(float *)(impl + 0xc0) = -508.0f - field_map_shift();
    g_orig_update_action_panel(panel);
}

/* The settings the game starts with, before it creates its window and device */
static void __cdecl hook_start_display(void *params)
{
    uint8_t *p = (uint8_t *)params;
    adjust_display_settings((uint32_t *)(p + 0x14), (uint32_t *)(p + 0x18), (uint32_t *)(p + 0x1c), p + 0x2c, p + 0x2d,
                            false);
    tz_log("ultrawide: starting at %ux%u %u Hz, fullscreen=%d", *(uint32_t *)(p + 0x14), *(uint32_t *)(p + 0x18),
           *(uint32_t *)(p + 0x1c), p[0x2d]);

    /* Some of the interface is laid out before the first frame */
    g_start_w = *(uint32_t *)(p + 0x14);
    g_start_h = *(uint32_t *)(p + 0x18);
    apply_ui_bounds_for_hud_mode();
    g_orig_start_display(params);
}

/* Confirm in Graphics Settings. The game applies its settings and saves them; ours go on top, unsaved. */
static void __cdecl hook_apply_graphics_settings(void)
{
    bool was_fullscreen = *g_fullscreen_ptr != 0;
    g_orig_apply_gfx();
    adjust_display_settings(g_res_x_ptr, g_res_y_ptr, g_refresh_ptr, g_vsync_ptr, g_fullscreen_ptr, was_fullscreen);
}

/*
 * On the very first launch with the patch, choose the display's own resolution if it is ultrawide and save it
 * as the game's setting. From then on the choice is the player's.
 */
static void __cdecl hook_read_config(void)
{
    static const uint8_t save_sig[8] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x6A, 0xFF };
    void *save = (void *)mem_rebase(0x005427a0u);
    uint32_t *res = (uint32_t *)mem_rebase(0x00e61c60u); /* width, height, refresh rate */
    int w, h;

    g_orig_read_config();
    config_desktop_size(&w, &h);
    if (config_is_first_launch() && g_cfg.ultrawide_enabled && is_wide_size((uint32_t)w, (uint32_t)h) &&
        (res[0] != (uint32_t)w || res[1] != (uint32_t)h) && memcmp(save, save_sig, sizeof(save_sig)) == 0)
    {
        tz_log("ultrawide: first launch, changing the resolution from %ux%u to %dx%d", res[0], res[1], w, h);
        res[0] = (uint32_t)w;
        res[1] = (uint32_t)h;
        res[2] = (uint32_t)config_display_hz();
        ((void (__cdecl *)(void))(uintptr_t)save)();
    }
}

/* --- Bink2 hooks for pre-rendered movie detection --- */
static void * WINAPI hook_bink_open(const char *name, uint32_t flags)
{
    void *res = g_orig_bink_open(name, flags);
    if (res)
    {
        LONG n = InterlockedIncrement(&g_active_bink_movies);
        tz_log("ultrawide: BinkOpen(%s) -> active=%ld", name ? name : "<null>", n);
    }
    return res;
}

static void WINAPI hook_bink_close(void *bink)
{
    if (bink)
    {
        LONG n = InterlockedDecrement(&g_active_bink_movies);
        if (n < 0)
        {
            InterlockedExchange(&g_active_bink_movies, 0);
            n = 0;
        }
        tz_log("ultrawide: BinkClose -> active=%ld", n);
    }
    g_orig_bink_close(bink);
}

static void try_hook_bink(void)
{
    if (g_bink_hooked)
        return;

    HMODULE h_bink = GetModuleHandleA("bink2w32.dll");
    if (!h_bink)
        return;

    void *p_open  = (void *)GetProcAddress(h_bink, "_BinkOpen@8");
    void *p_close = (void *)GetProcAddress(h_bink, "_BinkClose@4");
    if (p_open && p_close)
    {
        static const uint8_t bink_prolog[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8 };
        if (memcmp(p_open, bink_prolog, 6) == 0 && memcmp(p_close, bink_prolog, 6) == 0)
        {
            g_orig_bink_open  = (PFN_BinkOpen)mem_hook_trampoline(p_open, 6, (void *)(uintptr_t)hook_bink_open);
            g_orig_bink_close = (PFN_BinkClose)mem_hook_trampoline(p_close, 6, (void *)(uintptr_t)hook_bink_close);
            g_bink_hooked = true;
            tz_log("ultrawide: hooked bink2w32.dll (_BinkOpen@8=%p, _BinkClose@4=%p)", p_open, p_close);
        }
        else
        {
            g_bink_hooked = true;
            tz_log("ultrawide: WARNING - bink2w32.dll prologue mismatch, skipping Bink hook");
        }
    }
}

/* --- D3D9 helpers --- */
static void com_release(void *obj)
{
    if (!obj) return;
    void **vt = *(void ***)obj;
    ((PFN_IUnknown_Release)(uintptr_t)vt[2])(obj);
}

/* Returns true iff RenderTarget 0 is currently the primary swapchain backbuffer */
static bool is_rendering_to_backbuffer(void *dev)
{
    void **vt = *(void ***)dev;
    PFN_D3D9_GetBackBuffer   fn_get_bb = (PFN_D3D9_GetBackBuffer)(uintptr_t)vt[18];
    PFN_D3D9_GetRenderTarget fn_get_rt = (PFN_D3D9_GetRenderTarget)(uintptr_t)vt[38];

    void *bb = NULL;
    void *rt = NULL;
    bool match = false;

    if (fn_get_bb(dev, 0, 0, 0 /* D3DBACKBUFFER_TYPE_MONO */, &bb) == S_OK && bb)
    {
        if (fn_get_rt(dev, 0, &rt) == S_OK && rt)
        {
            match = (rt == bb);
            com_release(rt);
        }
        com_release(bb);
    }
    return match;
}

static void compute_pillarbox_rect(uint32_t bb_w, uint32_t bb_h, uint32_t *out_x, uint32_t *out_w)
{
    uint32_t w = (uint32_t)((float)bb_h * ASPECT_16_9 + 0.5f) & ~1u; /* even, so both bars match */
    if (w > bb_w)
        w = bb_w;

    *out_w = w;
    *out_x = (bb_w - w) / 2;
}

static HRESULT STDMETHODCALLTYPE hook_d3d9_reset(void *dev, TZ_D3DPRESENT_PARAMETERS *pp)
{
    if (pp)
    {
        if (g_cfg.vsync_mode == TZ_VSYNC_OFF)
            pp->PresentationInterval = TZ_D3DPRESENT_INTERVAL_IMMED;
        else if (g_cfg.vsync_mode == TZ_VSYNC_ON)
            pp->PresentationInterval = TZ_D3DPRESENT_INTERVAL_ONE;

        tz_log("d3d9: Reset(%ux%u, windowed=%d, %u Hz, interval=0x%x)",
               pp->BackBufferWidth, pp->BackBufferHeight, (int)pp->Windowed, pp->FullScreen_RefreshRateInHz,
               pp->PresentationInterval);
    }

    return g_orig_reset(dev, pp);
}

static HRESULT STDMETHODCALLTYPE hook_d3d9_clear(
    void *dev, DWORD count, const TZ_D3DRECT *rects, DWORD flags, DWORD color, float z, DWORD stencil)
{
    /* When clearing the entire backbuffer during cutscene pillarboxing, temporarily expand
     * the viewport to full screen so D3D9 doesn't clip the clear and leave flickering bars! */
    if (count == 0 && rects == NULL && g_draw_cutscene && is_rendering_to_backbuffer(dev))
    {
        void **vt = *(void ***)dev;
        PFN_D3D9_GetViewport    fn_get_vp = (PFN_D3D9_GetViewport)(uintptr_t)vt[48];
        PFN_D3D9_GetRenderState fn_get_rs = (PFN_D3D9_GetRenderState)(uintptr_t)vt[58];
        PFN_D3D9_SetRenderState fn_set_rs = (PFN_D3D9_SetRenderState)(uintptr_t)vt[57];

        TZ_D3DVIEWPORT9 saved_vp;
        DWORD saved_scissor = 0;
        bool has_vp = (fn_get_vp(dev, &saved_vp) == S_OK);
        fn_get_rs(dev, TZ_D3DRS_SCISSORTESTENABLE, &saved_scissor);

        uint32_t bb_w = 0, bb_h = 0;
        get_active_aspect(&bb_w, &bb_h);
        TZ_D3DVIEWPORT9 full_vp = { 0, 0, bb_w, bb_h, 0.0f, 1.0f };
        g_orig_set_vp(dev, &full_vp);
        if (saved_scissor)
            fn_set_rs(dev, TZ_D3DRS_SCISSORTESTENABLE, 0);

        HRESULT hr = g_orig_clear(dev, count, rects, flags, color, z, stencil);

        if (saved_scissor)
            fn_set_rs(dev, TZ_D3DRS_SCISSORTESTENABLE, saved_scissor);
        if (has_vp)
            g_orig_set_vp(dev, &saved_vp);
        return hr;
    }

    return g_orig_clear(dev, count, rects, flags, color, z, stencil);
}

static HRESULT STDMETHODCALLTYPE hook_d3d9_end_scene(void *dev)
{
    /* Clear left & right pillarbox strips to solid black INSIDE BeginScene/EndScene
     * with full-screen viewport & scissor disabled so D3D9 never clips the bar clears! */
    if (g_draw_bars && is_rendering_to_backbuffer(dev))
    {
        uint32_t bb_w = 0, bb_h = 0;
        get_active_aspect(&bb_w, &bb_h);
        uint32_t px = 0, pw = bb_w;
        compute_pillarbox_rect(bb_w, bb_h, &px, &pw);
        if (px > 0)
        {
            void **vt = *(void ***)dev;
            PFN_D3D9_GetViewport    fn_get_vp = (PFN_D3D9_GetViewport)(uintptr_t)vt[48];
            PFN_D3D9_GetRenderState fn_get_rs = (PFN_D3D9_GetRenderState)(uintptr_t)vt[58];
            PFN_D3D9_SetRenderState fn_set_rs = (PFN_D3D9_SetRenderState)(uintptr_t)vt[57];

            TZ_D3DVIEWPORT9 saved_vp;
            DWORD saved_scissor = 0;
            bool has_vp = (fn_get_vp(dev, &saved_vp) == S_OK);
            fn_get_rs(dev, TZ_D3DRS_SCISSORTESTENABLE, &saved_scissor);

            TZ_D3DVIEWPORT9 full_vp = { 0, 0, bb_w, bb_h, 0.0f, 1.0f };
            g_orig_set_vp(dev, &full_vp);
            if (saved_scissor)
                fn_set_rs(dev, TZ_D3DRS_SCISSORTESTENABLE, 0);

            TZ_D3DRECT bars[2] = {
                { 0, 0, (LONG)px, (LONG)bb_h },
                { (LONG)(px + pw), 0, (LONG)bb_w, (LONG)bb_h }
            };
            g_orig_clear(dev, 2, bars, TZ_D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0);

            if (saved_scissor)
                fn_set_rs(dev, TZ_D3DRS_SCISSORTESTENABLE, saved_scissor);
            if (has_vp)
                g_orig_set_vp(dev, &saved_vp);
        }
    }

    return g_orig_end_scene(dev);
}

static HRESULT STDMETHODCALLTYPE hook_d3d9_set_viewport(void *dev, const TZ_D3DVIEWPORT9 *vp)
{
    /* ONLY pillarbox full-screen backbuffer viewports during 3D cutscenes!
     * Never narrow offscreen render targets (prevents double-squashing). */
    if (vp && g_draw_cutscene && is_rendering_to_backbuffer(dev))
    {
        uint32_t bb_w = 0, bb_h = 0;
        get_active_aspect(&bb_w, &bb_h);

        if (vp->X == 0 && vp->Y == 0 && vp->Width >= bb_w - 4 && vp->Height >= bb_h - 4)
        {
            TZ_D3DVIEWPORT9 fixed = *vp;
            uint32_t px = 0, pw = bb_w;
            compute_pillarbox_rect(bb_w, bb_h, &px, &pw);
            fixed.X     = px;
            fixed.Width = pw;
            return g_orig_set_vp(dev, &fixed);
        }
    }
    return g_orig_set_vp(dev, vp);
}

static HRESULT STDMETHODCALLTYPE hook_d3d9_set_scissor_rect(void *dev, const RECT *rect)
{
    if (rect && g_draw_cutscene && is_rendering_to_backbuffer(dev))
    {
        uint32_t bb_w = 0, bb_h = 0;
        get_active_aspect(&bb_w, &bb_h);

        if ((uint32_t)(rect->right - rect->left) >= bb_w - 4 &&
            (uint32_t)(rect->bottom - rect->top) >= bb_h - 4)
        {
            uint32_t px = 0, pw = bb_w;
            compute_pillarbox_rect(bb_w, bb_h, &px, &pw);
            RECT fixed = *rect;
            fixed.left  = (LONG)px;
            fixed.right = (LONG)(px + pw);
            return g_orig_set_scissor(dev, &fixed);
        }
    }
    return g_orig_set_scissor(dev, rect);
}

static HRESULT STDMETHODCALLTYPE hook_d3d9_set_sampler_state(void *dev, DWORD sampler, DWORD type, DWORD value)
{
    if (g_cfg.force_anisotropy > 0 && !is_bink_movie_active())
    {
        if (type == TZ_D3DSAMP_MAXANISOTROPY)
        {
            value = (DWORD)g_cfg.force_anisotropy;
        }
        else if (type == TZ_D3DSAMP_MINFILTER && value == TZ_D3DTEXF_LINEAR)
        {
            value = TZ_D3DTEXF_ANISOTROPIC;
        }
    }
    return g_orig_set_samp(dev, sampler, type, value);
}

static HRESULT STDMETHODCALLTYPE hook_d3d9_set_texture(void *dev, DWORD stage, void *tex)
{
    return g_orig_set_tex(dev, stage, title_menu_map_texture(glyphs_map_texture(tex)));
}

static bool game_has_focus(void)
{
    DWORD pid = 0;
    HWND fg = GetForegroundWindow();
    return fg && GetWindowThreadProcessId(fg, &pid) && pid == GetCurrentProcessId();
}

static void poll_hotkeys_and_cursor(void)
{
    if (g_cfg.enable_hotkeys)
    {
        bool f9  = (GetAsyncKeyState(VK_F9)  & 0x8000) != 0;
        bool f10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
        bool f11 = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;

        /* Key state is tracked without focus too, so a key held while switching to the
         * game does not count as a new press */
        if (((f9 && !g_key_f9_down) || (f10 && !g_key_f10_down) || (f11 && !g_key_f11_down)) &&
            game_has_focus())
        {
            if (f9 && !g_key_f9_down)
                fps_cycle_limit();
            if (f10 && !g_key_f10_down)
                toggle_hud_mode();
            if (f11 && !g_key_f11_down)
                toggle_cutscene_pillarbox();
        }

        g_key_f9_down  = f9;
        g_key_f10_down = f10;
        g_key_f11_down = f11;
    }

    if (g_cfg.auto_hide_cursor)
    {
        POINT pt;
        if (GetCursorPos(&pt))
        {
            DWORD now = GetTickCount();
            if (pt.x != g_last_cursor_pos.x || pt.y != g_last_cursor_pos.y)
            {
                g_last_cursor_pos = pt;
                g_last_cursor_move_tick = now;
                if (g_cursor_hidden)
                {
                    ShowCursor(TRUE);
                    g_cursor_hidden = false;
                }
            }
            else if (!g_cursor_hidden && (now - g_last_cursor_move_tick) > 2500)
            {
                ShowCursor(FALSE);
                g_cursor_hidden = true;
            }
        }
    }
}

static HRESULT STDMETHODCALLTYPE hook_d3d9_present(void *dev, const RECT *src, const RECT *dst, HWND wnd, const RGNDATA *rgn)
{
    uint32_t bb_w = 0, bb_h = 0;
    get_active_aspect(&bb_w, &bb_h);
    autotest_on_present(dev, bb_w, bb_h);
    glyphs_on_present();
    poll_hotkeys_and_cursor();
    return g_orig_present(dev, src, dst, wnd, rgn);
}

static bool patch_vtable_slot(void **vtable, size_t slot, void *hook, void **out_orig)
{
    void *orig = vtable[slot];
    if (orig == hook)
        return true;
    if (out_orig)
        *out_orig = orig;
    return mem_write(&vtable[slot], &hook, sizeof(void *), false);
}

static void try_hook_d3d9_device(void)
{
    if (g_d3d_hooked || !g_d3d_device_ptr)
        return;

    void *dev = *g_d3d_device_ptr;
    if (!dev)
        return;

    void **vtable = *(void ***)dev;
    if (!vtable)
        return;

    patch_vtable_slot(vtable, 16, (void *)(uintptr_t)hook_d3d9_reset,            (void **)&g_orig_reset);
    patch_vtable_slot(vtable, 17, (void *)(uintptr_t)hook_d3d9_present,          (void **)&g_orig_present);
    patch_vtable_slot(vtable, 42, (void *)(uintptr_t)hook_d3d9_end_scene,        (void **)&g_orig_end_scene);
    patch_vtable_slot(vtable, 43, (void *)(uintptr_t)hook_d3d9_clear,            (void **)&g_orig_clear);
    patch_vtable_slot(vtable, 47, (void *)(uintptr_t)hook_d3d9_set_viewport,     (void **)&g_orig_set_vp);
    patch_vtable_slot(vtable, 65, (void *)(uintptr_t)hook_d3d9_set_texture,      (void **)&g_orig_set_tex);
    patch_vtable_slot(vtable, 69, (void *)(uintptr_t)hook_d3d9_set_sampler_state,(void **)&g_orig_set_samp);
    patch_vtable_slot(vtable, 75, (void *)(uintptr_t)hook_d3d9_set_scissor_rect, (void **)&g_orig_set_scissor);

    g_d3d_hooked = true;
    tz_log("d3d9: hooked live IDirect3DDevice9 vtable (dev=%p, backbuffer=%ux%u)",
           dev,
           g_bb_width_ptr ? *g_bb_width_ptr : 0,
           g_bb_height_ptr ? *g_bb_height_ptr : 0);
}

void ultrawide_on_frame(void)
{
    follow_resolution();
    update_pillarbox_state();
    glyphs_on_frame();
    pad_scheme_on_frame();
    if (!g_d3d_hooked)
        try_hook_d3d9_device();
    if (!g_bink_hooked)
        try_hook_bink();
    autotest_on_frame();
}

bool ultrawide_init(void)
{
    glyphs_init();
    g_d3d_device_ptr = (void    **)mem_rebase(0x01029468u);
    g_bb_width_ptr   = (uint32_t *)mem_rebase(0x01029424u);
    g_bb_height_ptr  = (uint32_t *)mem_rebase(0x01029420u);
    g_res_x_ptr      = (uint32_t *)mem_rebase(0x02140ad8u);
    g_res_y_ptr      = (uint32_t *)mem_rebase(0x02140adcu);
    g_refresh_ptr    = (uint32_t *)mem_rebase(0x02140ae0u);
    g_vsync_ptr      = (uint8_t  *)mem_rebase(0x02140af0u);
    g_fullscreen_ptr = (uint8_t  *)mem_rebase(0x02140af1u);
    g_ui_bounds      = (int32_t  *)mem_rebase(0x00d578f4u);
    g_overlay_width  = (float    *)mem_rebase(0x00e61bf4u);
    g_fade_width     = (float    *)mem_rebase(0x0213cb6cu);
    g_game_state     = (volatile uint8_t *)mem_rebase(0x02130308u);

    mem_make_writable(g_ui_bounds, 12 * sizeof(int32_t));

    /* 1. Hook MatrixPerspectiveFov (0x00959190) */
    static const uint8_t sig_persp[] = {
        0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x3C, 0x8B, 0x45,
        0x08, 0xD9, 0x45, 0x0C, 0x89, 0x45, 0xF4, 0xD9,
        0x5D, 0xCC, 0xD9, 0x45, 0x10
    };
    static const char mask_persp[] = "xxxxxxxxxxxxxxxxxxxxx";

    void *persp_addr = mem_scan(sig_persp, mask_persp, sizeof(sig_persp));
    if (persp_addr)
    {
        g_orig_persp_fov = (PFN_MatrixPerspectiveFov)mem_hook_trampoline(
            persp_addr, 6, (void *)(uintptr_t)hook_matrix_perspective_fov
        );
        tz_log("ultrawide: hooked MatrixPerspectiveFov at %p", persp_addr);
    }

    /* 2. Hook MatrixOrtho (0x00959260) */
    static const uint8_t sig_ortho[] = {
        0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x54, 0x8B, 0x45,
        0x08, 0xD9, 0x45, 0x0C, 0xD9, 0x5D, 0xB4, 0x89,
        0x45, 0xF4
    };
    static const char mask_ortho[] = "xxxxxxxxxxxxxxxxxx";

    void *ortho_addr = mem_scan(sig_ortho, mask_ortho, sizeof(sig_ortho));
    if (ortho_addr)
    {
        g_orig_ortho = (PFN_MatrixOrtho)mem_hook_trampoline(
            ortho_addr, 6, (void *)(uintptr_t)hook_matrix_ortho
        );
        tz_log("ultrawide: hooked MatrixOrtho at %p", ortho_addr);
    }

    /* 3. Hook ApplyGraphicsSettings (0x004eca40) */
    static const uint8_t sig_apply_gfx[] = {
        0xA1, 0x00, 0x00, 0x00, 0x00, 0x8B, 0x48, 0x10,
        0x89, 0x0D, 0x00, 0x00, 0x00, 0x00, 0x8B, 0x50,
        0x14, 0x89, 0x15
    };
    static const char mask_apply_gfx[] = "x????xxxxx????xxxxx";

    void *apply_addr = mem_scan(sig_apply_gfx, mask_apply_gfx, sizeof(sig_apply_gfx));
    if (apply_addr)
    {
        g_orig_apply_gfx = (PFN_ApplyGraphicsSettings)mem_hook_trampoline(
            apply_addr, 5, (void *)(uintptr_t)hook_apply_graphics_settings
        );
        tz_log("ultrawide: hooked ApplyGraphicsSettings at %p", apply_addr);
    }

    uint8_t *start = (uint8_t *)mem_rebase(0x0095c0a0u);
    static const uint8_t sig_start[11] = { 0x55, 0x8B, 0xEC, 0x51, 0x56, 0x57, 0x68, 0x20, 0x32, 0x00, 0x00 };
    if (memcmp(start, sig_start, sizeof(sig_start)) == 0)
        g_orig_start_display = (PFN_StartDisplay)mem_hook_trampoline(start, 6, (void *)(uintptr_t)hook_start_display);

    uint8_t *read_config = (uint8_t *)mem_rebase(0x00542560u);
    static const uint8_t sig_read[9] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x08, 0x01, 0x00, 0x00 };
    if (memcmp(read_config, sig_read, sizeof(sig_read)) == 0)
        g_orig_read_config = (PFN_ReadGameConfig)mem_hook_trampoline(read_config, 9, (void *)(uintptr_t)hook_read_config);

    /* 4. Fix TO12::CCrossFade area-transition quad width (0x0063d78f):
     *    Game sets sprite.scaleX = [0x02131f14] (1280/bb_w) and scaleY = [0x02131f18] (720/bb_h).
     *    In ultrawide ortho (virt_w = 720 * aspect), scaleX must equal scaleY (720/bb_h) so
     *    the bb_w x bb_h snapshot fills the entire 21:9 screen cleanly with zero side artifacts!
     *    The patched code below reads variables of ours that hold the stock values at 16:9. */
    if (g_cfg.ultrawide_enabled)
    {
        uint8_t *cf = (uint8_t *)mem_rebase(0x0063d78fu);
        uint32_t sx_va = (uint32_t)mem_rebase(0x02131f14u);
        uint32_t ours_va = (uint32_t)(uintptr_t)&g_crossfade_scale_x;
        uint32_t cur_imm = 0;
        memcpy(&cur_imm, cf + 1, 4);
        if (cf[0] == 0xA1 && cur_imm == sx_va && cf[5] == 0x89 && cf[6] == 0x47 && cf[7] == 0x3C)
        {
            if (mem_write(cf + 1, &ours_va, 4, true))
                tz_log("ultrawide: fixed CCrossFade full-width transition scaling at 0x0063D78F");
        }

        /* 5. Hook RenderNaviMap (0x00671060) to anchor field minimap to 21:9 top-left corner */
        uint8_t *nm = (uint8_t *)mem_rebase(0x00671060u);
        if (nm[0] == 0x55 && nm[1] == 0x8B && nm[2] == 0xEC &&
            nm[3] == 0x83 && nm[4] == 0xE4 && nm[5] == 0xF0)
        {
            g_orig_render_navimap = (PFN_RenderNaviMap)mem_hook_trampoline(
                nm, 6, (void *)(uintptr_t)hook_render_navimap
            );
            tz_log("ultrawide: hooked RenderNaviMap at %p for top-left ultrawide minimap", (void *)nm);
        }

        /* CPlayerActionPanel::Update, in the class's virtual function table */
        void **panel_update = (void **)mem_rebase(0x00d6f82cu);
        void *hook = (void *)(uintptr_t)hook_update_action_panel;
        if (*panel_update == (void *)mem_rebase(0x00687080u) &&
            *(float *)mem_rebase(0x00d98034u) == -508.0f)
        {
            g_orig_update_action_panel = (PFN_UpdateActionPanel)(uintptr_t)*panel_update;
            mem_write(panel_update, &hook, sizeof(hook), false);
        }

        /* 6. Native 21:9 Area Map (RenderNaviMap aspect at 0x006711FD + CAreaMapTask gradients) */
        uint8_t *am_asp = (uint8_t *)mem_rebase(0x006711fdu);
        static const uint8_t exp_am_asp[7] = { 0xD9, 0x9C, 0x24, 0x9C, 0x00, 0x00, 0x00 };
        if (memcmp(am_asp, exp_am_asp, 7) == 0)
        {
            uint8_t patch[7] = { 0xE8, 0, 0, 0, 0, 0x90, 0x90 };
            int32_t rel = (int32_t)((uintptr_t)navimap_aspect_stub - ((uintptr_t)am_asp + 5));
            memcpy(patch + 1, &rel, 4);
            if (mem_write(am_asp, patch, 7, true))
                tz_log("ultrawide: patched Area Map native 21:9 aspect at 0x006711FD");
        }

        /* Widen CAreaMapTask top/bottom gradient banners (0x0062894E & 0x006289B3) to overlay_w */
        uint32_t rdata_1280 = (uint32_t)mem_rebase(0x00d5043cu);
        uint32_t ov_w_va    = (uint32_t)(uintptr_t)g_overlay_width;
        uint32_t grad_sites[2] = { 0x0062894eu, 0x006289b3u };
        for (int i = 0; i < 2; i++)
        {
            uint8_t *p = (uint8_t *)mem_rebase(grad_sites[i]);
            uint32_t cur = 0;
            memcpy(&cur, p + 2, 4);
            if (p[0] == 0xD9 && p[1] == 0x05 && cur == rdata_1280)
                mem_write(p + 2, &ov_w_va, 4, true);
        }

        /* Shift CAreaMapTask left edge fade (0x00628CCD) to -half_w - 2 */
        uint8_t *am_left = (uint8_t *)mem_rebase(0x00628ccdu);
        uint32_t rdata_m642 = (uint32_t)mem_rebase(0x00d98160u);
        uint32_t am_left_va = (uint32_t)(uintptr_t)&g_areamap_left_x;
        uint32_t cur_left = 0;
        memcpy(&cur_left, am_left + 2, 4);
        if (am_left[0] == 0xD9 && am_left[1] == 0x05 && cur_left == rdata_m642)
            mem_write(am_left + 2, &am_left_va, 4, true);

        /* The pause menu's dimmer is created once, before the first frame: wide enough for any resolution */
        uint8_t *pd = (uint8_t *)mem_rebase(0x00680494u);
        uint32_t pd_va = (uint32_t)(uintptr_t)&g_pause_dimmer_width;
        uint32_t cur_pd = 0;
        memcpy(&cur_pd, pd + 2, 4);
        if (pd[0] == 0xD9 && pd[1] == 0x05 && cur_pd == ov_w_va)
            mem_write(pd + 2, &pd_va, 4, true);

        /* 7. Align Pause Map Legend (0x00676D79) directly under 21:9 top-left minimap */
        uint8_t *pl = (uint8_t *)mem_rebase(0x00676d79u);
        uint32_t rdata_m544 = (uint32_t)mem_rebase(0x00d56eb4u);
        uint32_t pl_va = (uint32_t)(uintptr_t)&g_pause_legend_x;
        uint32_t cur_pl = 0;
        memcpy(&cur_pl, pl + 2, 4);
        if (pl[0] == 0xD9 && pl[1] == 0x05 && cur_pl == rdata_m544)
        {
            if (mem_write(pl + 2, &pl_va, 4, true))
                tz_log("ultrawide: aligned Pause Map Legend at 0x00676D79");
        }
    }

    tz_log("ultrawide: initialized (enabled=%d, custom resolution=%dx%d, borderless=%d, hud=%s, fov=%.2f)",
           (int)g_cfg.ultrawide_enabled, g_cfg.width, g_cfg.height,
           (int)g_cfg.borderless_fullscreen,
           g_cfg.hud_mode == TZ_HUD_SPAN ? "span" : "centered",
           g_cfg.fov_multiplier);
    return true;
}
