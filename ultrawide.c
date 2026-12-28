/*
 * Tales of Zestiria Unified Patch - Ultrawide, HUD, Cutscene Pillarbox, D3D9 & Bink Hooks
 *
 * Verified binary hook points:
 *  - 0x00959190: MatrixPerspectiveFov(out, fovY, aspect, nearZ, farZ) -> Hor+ 3D & 16:9 cutscene drop
 *  - 0x00959260: MatrixOrtho(out, left, right, bottom, top, nearZ, farZ) -> 1:1 unstretched 2D HUD & 16:9 Bink
 *  - 0x00d578f4..0x00d57920: UI virtual canvas constants (SCREEN_WIDTH/LEFT/RIGHT, SAFE_SCREEN_*)
 *  - 0x004eca40 / 0x02140ad8..0x02140af1: resolution_X, resolution_Y, vsync, fullscreen
 *  - 0x01029468: live IDirect3DDevice9* (hooked via vtable without touching DXVK's d3d9.dll!)
 *      * Reset (slot 16): resolution, borderless, VSync override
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
#include "pad_scheme.h"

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
typedef void (__stdcall *PFN_RenderNaviMap)(void *navi_map, void *params);

typedef void * (WINAPI *PFN_BinkOpen)(const char *name, uint32_t flags);
typedef void   (WINAPI *PFN_BinkClose)(void *bink);

static PFN_MatrixPerspectiveFov  g_orig_persp_fov      = NULL;
static PFN_MatrixOrtho           g_orig_ortho          = NULL;
static PFN_ApplyGraphicsSettings g_orig_apply_gfx      = NULL;
static PFN_RenderNaviMap         g_orig_render_navimap = NULL;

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
static float g_areamap_aspect = 16.0f / 9.0f;
static float g_areamap_left_x = -642.0f;
static float g_pause_legend_x = -544.0f;

/*
 * Naked stub replacing `fstp dword [esp + 0x9c]` (7 bytes at 0x006711FD) inside RenderNaviMap.
 * When rendering the full-screen Area Map (aspect > 1.5, i.e. 16:9, NOT the 1.0 circular minimap),
 * overrides the map aspect with g_areamap_aspect (e.g. 21:9) so BOTH the map ortho camera
 * (0x0067136A) and the display quad width (0x00671D23) expand natively to 21:9 at 1:1 ratio!
 */
__attribute__((naked)) static void navimap_aspect_stub(void)
{
    __asm__ __volatile__(
        "fstps 0xa0(%%esp)\n\t"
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

/* --- Animated 16:9 pillarbox transition (bars roll in/out gradually) --- */
static float          g_pb_cutscene = 0.0f; /* eased cutscene pillarbox progress (drives FOV/viewport/ortho) */
static float          g_pb_bars     = 0.0f; /* eased bar-blackout progress (cutscene/movie/menu) */
static int64_t        g_pb_last_qpc = 0;
static LARGE_INTEGER  g_pb_freq = { { 0, 0 } };

static float smoothstep01(float t)
{
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    return t * t * (3.0f - 2.0f * t);
}

static float ease_toward(float cur, float target, double dt_sec)
{
    int ms = g_cfg.pillarbox_transition_ms;
    if (ms <= 0)
        return target;
    double speed = 1.0 / ((double)ms / 1000.0);
    double diff  = (double)target - (double)cur;
    if (diff == 0.0)
        return cur;
    double step = speed * dt_sec;
    if (fabs(diff) <= step)
        return target;
    return cur + (float)((diff > 0.0 ? 1.0 : -1.0) * step);
}

/* Auto-hide cursor state */
static POINT  g_last_cursor_pos = { -1, -1 };
static DWORD  g_last_cursor_move_tick = 0;
static bool   g_cursor_hidden = false;

/* Hotkey edge-trigger state */
static bool g_key_f9_down  = false;
static bool g_key_f10_down = false;
static bool g_key_f11_down = false;

/* False when the target is narrower than 16:9 (16:10, Steam Deck). The patch has no layout
 * for those shapes, so the game's own choice of resolution is kept there. */
static bool should_force_resolution(void)
{
    return g_cfg.ultrawide_enabled && g_cfg.width > 0 && g_cfg.height > 0 &&
           (float)g_cfg.width / (float)g_cfg.height >= ASPECT_16_9 - 0.02f;
}

static float get_active_aspect(uint32_t *out_w, uint32_t *out_h)
{
    uint32_t w = (g_bb_width_ptr  && *g_bb_width_ptr  > 0) ? *g_bb_width_ptr  : (uint32_t)g_cfg.width;
    uint32_t h = (g_bb_height_ptr && *g_bb_height_ptr > 0) ? *g_bb_height_ptr : (uint32_t)g_cfg.height;
    if (w == 0) w = 1920;
    if (h == 0) h = 1080;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return (float)w / (float)h;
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
    if (!g_cfg.ultrawide_enabled)
        return false;

    float aspect = get_active_aspect(NULL, NULL);
    if (aspect <= ASPECT_16_9 + 0.02f)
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
    if (!g_cfg.ultrawide_enabled || !g_cfg.menu_pillarbox || !g_game_state)
        return false;

    float aspect = get_active_aspect(NULL, NULL);
    if (aspect <= ASPECT_16_9 + 0.02f)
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

/*
 * Advance the animated pillarbox progress values once per frame.
 * g_pb_cutscene eases toward the in-engine-cutscene state (perspective/viewport),
 * while g_pb_bars eases toward any bar-blackout cause (cutscene/movie/menu).
 */
static void update_pillarbox_transitions(void)
{
    if (!g_cfg.ultrawide_enabled)
    {
        g_pb_cutscene = 0.0f;
        g_pb_bars     = 0.0f;
        g_pb_last_qpc = 0;
        return;
    }

    if (g_pb_freq.QuadPart == 0)
    {
        QueryPerformanceFrequency(&g_pb_freq);
        if (g_pb_freq.QuadPart == 0)
            g_pb_freq.QuadPart = 10000000;
    }

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    float target_cut = ultrawide_is_pillarbox_active() ? 1.0f : 0.0f;
    bool  bars = ultrawide_is_pillarbox_active() ||
                 (g_cfg.movie_pillarbox && is_bink_movie_active()) ||
                 ultrawide_is_menu_pillarbox_active();
    float target_bars = bars ? 1.0f : 0.0f;

    if (g_pb_last_qpc == 0)
    {
        /* First update: snap so boot/load screens don't visibly sweep in. */
        g_pb_cutscene = target_cut;
        g_pb_bars     = target_bars;
        g_pb_last_qpc = now.QuadPart;
        return;
    }

    double dt = (double)(now.QuadPart - g_pb_last_qpc) / (double)g_pb_freq.QuadPart;
    g_pb_last_qpc = now.QuadPart;
    if (dt < 0.0) dt = 0.0;
    if (dt > 0.1) dt = 0.1;

    g_pb_cutscene = ease_toward(g_pb_cutscene, target_cut, dt);
    g_pb_bars     = ease_toward(g_pb_bars,     target_bars, dt);
}

static void apply_ui_bounds_for_hud_mode(void)
{
    if (!g_ui_bounds)
        return;

    float aspect = get_active_aspect(NULL, NULL);
    int32_t virt_w = 1280;

    if (g_cfg.ultrawide_enabled && g_cfg.hud_mode == TZ_HUD_SPAN && aspect > ASPECT_16_9 + 0.02f)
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
    bool is_uw = (g_cfg.ultrawide_enabled && aspect > ASPECT_16_9 + 0.02f);
    float full_w = is_uw ? (720.0f * aspect) : 1280.0f;
    if (g_overlay_width)
        *g_overlay_width = full_w;
    if (g_fade_width)
        *g_fade_width = full_w;

    g_areamap_aspect = is_uw ? aspect : ASPECT_16_9;
    g_areamap_left_x = is_uw ? (-0.5f * full_w - 2.0f) : -642.0f;
    g_pause_legend_x = (is_uw && g_cfg.hud_mode == TZ_HUD_SPAN) ? (float)(-safe_half_w) : -544.0f;

    tz_log("ultrawide: UI virtual bounds updated -> width=%d (left=%d, right=%d, safe=%d..%d, overlay_w=%.1f)",
           virt_w, -half_w, half_w, -safe_half_w, safe_half_w, full_w);
}

void ultrawide_toggle_hud_mode(void)
{
    g_cfg.hud_mode = (g_cfg.hud_mode == TZ_HUD_SPAN) ? TZ_HUD_CENTERED : TZ_HUD_SPAN;
    apply_ui_bounds_for_hud_mode();
    tz_log("ultrawide: HUD mode -> %s", g_cfg.hud_mode == TZ_HUD_SPAN ? "span" : "centered");
}

void ultrawide_toggle_cutscene_pillarbox(void)
{
    g_cfg.cutscene_pillarbox = !g_cfg.cutscene_pillarbox;
    tz_log("ultrawide: CutscenePillarbox -> %d", (int)g_cfg.cutscene_pillarbox);
}

/*
 * Hook for MatrixPerspectiveFov (0x00959190):
 * True Hor+ ultrawide during gameplay, automatic 16:9 during cutscenes/movies.
 */
static void __cdecl hook_matrix_perspective_fov(void *out, float fovY, float aspect, float nearZ, float farZ)
{
    if (g_cfg.ultrawide_enabled && fabsf(aspect - ASPECT_16_9) < 0.05f)
    {
        float actual_aspect = get_active_aspect(NULL, NULL);
        if (actual_aspect > ASPECT_16_9 + 0.02f)
        {
            /* Ease the projection from 21:9 back to 16:9, and the player's FOV multiplier back to
             * the director's framing, as cutscene bars roll in. */
            float p = smoothstep01(g_pb_cutscene);
            if (p <= 0.0f && g_cfg.movie_pillarbox && is_bink_movie_active())
                p = 1.0f;

            aspect = ASPECT_16_9 + (actual_aspect - ASPECT_16_9) * (1.0f - p);
            float mult = 1.0f + (g_cfg.fov_multiplier - 1.0f) * (1.0f - p);
            if (mult != 1.0f)
            {
                fovY *= mult;
                if (fovY < 0.1f) fovY = 0.1f;
                if (fovY > 2.6f) fovY = 2.6f;
            }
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
    float p = g_cfg.ultrawide_enabled ? smoothstep01(g_pb_cutscene) : 0.0f;
    if (p < 1.0f)
    {
        float actual_aspect = get_active_aspect(NULL, NULL);
        if (actual_aspect > ASPECT_16_9 + 0.02f)
        {
            float w = fabsf(right - left);
            float h = fabsf(top - bottom);
            if (h > 1.0f)
            {
                float ortho_aspect = w / h;
                if (fabsf(w - 1280.0f) < 4.0f && fabsf(h - 720.0f) < 4.0f && fabsf(ortho_aspect - ASPECT_16_9) < 0.05f)
                {
                    /* Ease 2D ortho (HUD/subtitles) back to 16:9 alongside the world. */
                    float ratio = actual_aspect / ASPECT_16_9;
                    float eff_ratio = 1.0f + (ratio - 1.0f) * (1.0f - p);
                    float mid   = 0.5f * (left + right);
                    float half  = 0.5f * (right - left) * eff_ratio;
                    left  = mid - half;
                    right = mid + half;
                }
            }
        }
    }

    g_orig_ortho(out, left, right, bottom, top, nearZ, farZ);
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
    bool shifted = false;

    if (g_cfg.ultrawide_enabled && g_cfg.hud_mode == TZ_HUD_SPAN &&
        !ultrawide_is_pillarbox_active() && !ultrawide_is_menu_pillarbox_active())
    {
        float actual_aspect = get_active_aspect(NULL, NULL);
        if (actual_aspect > ASPECT_16_9 + 0.02f && orig_x < -100.0f)
        {
            /* Shift top-left field minimap from 16:9 left edge to 21:9 top-left corner */
            float extra_half = (720.0f * actual_aspect - 1280.0f) * 0.5f;
            *px = orig_x - extra_half;
            shifted = true;
        }
    }

    g_orig_render_navimap(navi_map, params);

    if (shifted)
        *px = orig_x;
}

static void enforce_display_globals(void)
{
    if (should_force_resolution() && g_res_x_ptr && g_res_y_ptr)
    {
        *g_res_x_ptr = (uint32_t)g_cfg.width;
        *g_res_y_ptr = (uint32_t)g_cfg.height;
    }
    if (g_cfg.borderless_fullscreen && g_fullscreen_ptr)
    {
        *g_fullscreen_ptr = 0;
    }
    if (g_vsync_ptr)
    {
        if (g_cfg.vsync_mode == TZ_VSYNC_OFF)
            *g_vsync_ptr = 0;
        else if (g_cfg.vsync_mode == TZ_VSYNC_ON)
            *g_vsync_ptr = 1;
    }
}

static void __cdecl hook_apply_graphics_settings(void)
{
    g_orig_apply_gfx();
    enforce_display_globals();
    apply_ui_bounds_for_hud_mode();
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

static void compute_pillarbox_rect(uint32_t bb_w, uint32_t bb_h, float progress, uint32_t *out_x, uint32_t *out_w)
{
    uint32_t target_w = (uint32_t)((float)bb_h * ASPECT_16_9 + 0.5f);
    if (target_w > bb_w)
        target_w = bb_w;

    /* Interpolate content width between full-screen and 16:9, snapped to an even
     * pixel count so the two side bars stay symmetric and never shimmer. */
    uint32_t w = (uint32_t)((float)bb_w + ((float)target_w - (float)bb_w) * progress + 0.5f);
    w &= ~1u;
    if (w < target_w) w = target_w;
    if (w > bb_w)     w = bb_w;

    *out_w = w;
    *out_x = (bb_w - w) / 2;
}

static HRESULT STDMETHODCALLTYPE hook_d3d9_reset(void *dev, TZ_D3DPRESENT_PARAMETERS *pp)
{
    if (pp)
    {
        if (should_force_resolution())
        {
            pp->BackBufferWidth  = (UINT)g_cfg.width;
            pp->BackBufferHeight = (UINT)g_cfg.height;
        }
        if (g_cfg.borderless_fullscreen)
        {
            pp->Windowed = TRUE;
            pp->FullScreen_RefreshRateInHz = 0;
        }
        if (g_cfg.vsync_mode == TZ_VSYNC_OFF)
            pp->PresentationInterval = TZ_D3DPRESENT_INTERVAL_IMMED;
        else if (g_cfg.vsync_mode == TZ_VSYNC_ON)
            pp->PresentationInterval = TZ_D3DPRESENT_INTERVAL_ONE;

        tz_log("d3d9: Reset(%ux%u, windowed=%d, interval=0x%x)",
               pp->BackBufferWidth, pp->BackBufferHeight, (int)pp->Windowed, pp->PresentationInterval);
    }

    HRESULT hr = g_orig_reset(dev, pp);
    apply_ui_bounds_for_hud_mode();
    return hr;
}

static HRESULT STDMETHODCALLTYPE hook_d3d9_clear(
    void *dev, DWORD count, const TZ_D3DRECT *rects, DWORD flags, DWORD color, float z, DWORD stencil)
{
    /* When clearing the entire backbuffer during cutscene pillarboxing, temporarily expand
     * the viewport to full screen so D3D9 doesn't clip the clear and leave flickering bars! */
    if (count == 0 && rects == NULL && smoothstep01(g_pb_cutscene) > 0.0f && is_rendering_to_backbuffer(dev))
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
    if (smoothstep01(g_pb_bars) > 0.0f &&
        is_rendering_to_backbuffer(dev))
    {
        uint32_t bb_w = 0, bb_h = 0;
        get_active_aspect(&bb_w, &bb_h);
        uint32_t px = 0, pw = bb_w;
        compute_pillarbox_rect(bb_w, bb_h, smoothstep01(g_pb_bars), &px, &pw);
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
    if (vp && smoothstep01(g_pb_cutscene) > 0.0f && is_rendering_to_backbuffer(dev))
    {
        uint32_t bb_w = 0, bb_h = 0;
        get_active_aspect(&bb_w, &bb_h);

        if (vp->X == 0 && vp->Y == 0 && vp->Width >= bb_w - 4 && vp->Height >= bb_h - 4)
        {
            TZ_D3DVIEWPORT9 fixed = *vp;
            uint32_t px = 0, pw = bb_w;
            compute_pillarbox_rect(bb_w, bb_h, smoothstep01(g_pb_cutscene), &px, &pw);
            fixed.X     = px;
            fixed.Width = pw;
            return g_orig_set_vp(dev, &fixed);
        }
    }
    return g_orig_set_vp(dev, vp);
}

static HRESULT STDMETHODCALLTYPE hook_d3d9_set_scissor_rect(void *dev, const RECT *rect)
{
    if (rect && smoothstep01(g_pb_cutscene) > 0.0f && is_rendering_to_backbuffer(dev))
    {
        uint32_t bb_w = 0, bb_h = 0;
        get_active_aspect(&bb_w, &bb_h);

        if ((uint32_t)(rect->right - rect->left) >= bb_w - 4 &&
            (uint32_t)(rect->bottom - rect->top) >= bb_h - 4)
        {
            uint32_t px = 0, pw = bb_w;
            compute_pillarbox_rect(bb_w, bb_h, smoothstep01(g_pb_cutscene), &px, &pw);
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
    return g_orig_set_tex(dev, stage, glyphs_map_texture(tex));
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
                fps_cycle_mode();
            if (f10 && !g_key_f10_down)
                ultrawide_toggle_hud_mode();
            if (f11 && !g_key_f11_down)
                ultrawide_toggle_cutscene_pillarbox();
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
    apply_ui_bounds_for_hud_mode();
    tz_log("d3d9: hooked live IDirect3DDevice9 vtable (dev=%p, backbuffer=%ux%u)",
           dev,
           g_bb_width_ptr ? *g_bb_width_ptr : 0,
           g_bb_height_ptr ? *g_bb_height_ptr : 0);
}

void ultrawide_on_frame(void)
{
    update_pillarbox_transitions();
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
    g_vsync_ptr      = (uint8_t  *)mem_rebase(0x02140af0u);
    g_fullscreen_ptr = (uint8_t  *)mem_rebase(0x02140af1u);
    g_ui_bounds      = (int32_t  *)mem_rebase(0x00d578f4u);
    g_overlay_width  = (float    *)mem_rebase(0x00e61bf4u);
    g_fade_width     = (float    *)mem_rebase(0x0213cb6cu);
    g_game_state     = (volatile uint8_t *)mem_rebase(0x02130308u);

    mem_make_writable(g_ui_bounds, 12 * sizeof(int32_t));
    apply_ui_bounds_for_hud_mode();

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

    if (g_cfg.ultrawide_enabled && !should_force_resolution())
        tz_log("ultrawide: %dx%d is narrower than 16:9, keeping the game's own resolution",
               g_cfg.width, g_cfg.height);
    enforce_display_globals();

    /* 4. Fix TO12::CCrossFade area-transition quad width (0x0063d78f):
     *    Game sets sprite.scaleX = [0x02131f14] (1280/bb_w) and scaleY = [0x02131f18] (720/bb_h).
     *    In ultrawide ortho (virt_w = 720 * aspect), scaleX must equal scaleY (720/bb_h) so
     *    the bb_w x bb_h snapshot fills the entire 21:9 screen cleanly with zero side artifacts! */
    if (g_cfg.ultrawide_enabled)
    {
        uint8_t *cf = (uint8_t *)mem_rebase(0x0063d78fu);
        uint32_t sx_va = (uint32_t)mem_rebase(0x02131f14u);
        uint32_t sy_va = (uint32_t)mem_rebase(0x02131f18u);
        uint32_t cur_imm = 0;
        memcpy(&cur_imm, cf + 1, 4);
        if (should_force_resolution() && cf[0] == 0xA1 && cur_imm == sx_va && cf[5] == 0x89 && cf[6] == 0x47 && cf[7] == 0x3C)
        {
            if (mem_write(cf + 1, &sy_va, 4, true))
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

    tz_log("ultrawide: initialized (enabled=%d, target=%dx%d, borderless=%d, hud=%s, fov=%.2f)",
           (int)g_cfg.ultrawide_enabled, g_cfg.width, g_cfg.height,
           (int)g_cfg.borderless_fullscreen,
           g_cfg.hud_mode == TZ_HUD_SPAN ? "span" : "centered",
           g_cfg.fov_multiplier);
    return true;
}
