/*
 * Non-intrusive Automated Headless Test Harness (dormant unless TZ_AUTOTEST_SCRIPT is set).
 *
 * Features:
 *  - Captures GPU backbuffer screenshots directly from IDirect3DDevice9 (no window capture needed).
 *  - Injects synthetic SDL2 keyboard events & keystate via SDL2 dynapi table (zero desktop input).
 *  - Measures real FPS/frame-time telemetry and cleanly exits on script completion.
 */
#include "autotest.h"
#include "config.h"
#include "fps.h"
#include "ultrawide.h"
#include "memory.h"
#include "pad_scheme.h"
#include "sdl_bridge.h"

#include <xinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Minimal D3D9 surface structs/methods for GPU backbuffer readback */
typedef struct {
    DWORD Format;
    DWORD Type;
    DWORD Usage;
    DWORD Pool;
    DWORD MultiSampleType;
    DWORD MultiSampleQuality;
    UINT  Width;
    UINT  Height;
} TZ_D3DSURFACE_DESC;

typedef struct {
    INT   Pitch;
    void *pBits;
} TZ_D3DLOCKED_RECT;

typedef ULONG   (STDMETHODCALLTYPE *PFN_Rel)(void *obj);
typedef HRESULT (STDMETHODCALLTYPE *PFN_GetBB)(void *dev, UINT sc, UINT idx, DWORD type, void **ppSurf);
typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateOffscreen)(void *dev, UINT w, UINT h, DWORD fmt, DWORD pool, void **ppSurf, HANDLE *pShared);
typedef HRESULT (STDMETHODCALLTYPE *PFN_GetRTData)(void *dev, void *pRT, void *pDst);
typedef HRESULT (STDMETHODCALLTYPE *PFN_SurfGetDesc)(void *surf, TZ_D3DSURFACE_DESC *desc);
typedef HRESULT (STDMETHODCALLTYPE *PFN_SurfLockRect)(void *surf, TZ_D3DLOCKED_RECT *lr, const RECT *rect, DWORD flags);
typedef HRESULT (STDMETHODCALLTYPE *PFN_SurfUnlockRect)(void *surf);

#define TZ_D3DPOOL_SYSTEMMEM 2u
#define TZ_D3DLOCK_READONLY  0x00000010u

/* Minimal SDL2 event struct (56 bytes on SDL2) */
typedef struct {
    uint32_t type;      /* 0x300 = SDL_KEYDOWN, 0x301 = SDL_KEYUP */
    uint32_t timestamp;
    uint32_t windowID;
    uint8_t  state;     /* 1 = pressed, 0 = released */
    uint8_t  repeat;
    uint8_t  padding2;
    uint8_t  padding3;
    int32_t  scancode;
    int32_t  sym;
    uint16_t mod;
    uint16_t pad_mod;
    uint32_t unused;
    uint8_t  rest[20];
} TZ_SDL_Event;

typedef int            (__cdecl *PFN_SDL_PollEvent)(TZ_SDL_Event *ev);
typedef const uint8_t* (__cdecl *PFN_SDL_GetKeyboardState)(int *numkeys);

typedef enum {
    CMD_WAIT,
    CMD_FPS,
    CMD_CUTSCENEFPS,
    CMD_FOV,
    CMD_CUTPILLAR,
    CMD_WAITFLAG,
    CMD_HUD,
    CMD_KEY,
    CMD_PAD,
    CMD_STICK,
    CMD_SHOT,
    CMD_STATS,
    CMD_PADMODE,
    CMD_GLYPHS,
    CMD_RECORD,
    CMD_TEXTSCROLL,
    CMD_LUA,
    CMD_LUAWAIT,
    CMD_EXIT
} CmdType;

typedef struct {
    CmdType type;
    int     arg1;
    int     arg2;
    int     arg3;
    char    text[128];
} TestCmd;

#define MAX_TEST_CMDS 512
#define MAX_SYNTH_EVS 32

static bool    g_active = false;
static char    g_out_dir[MAX_PATH] = {0};
static TestCmd g_cmds[MAX_TEST_CMDS];
static int     g_num_cmds = 0;
static int     g_cur_cmd = 0;
static DWORD   g_cmd_start_tick = 0;
static bool    g_cmd_started = false;

/* Synthetic SDL2 input state */
static bool                     g_sdl_hooked = false;
static PFN_SDL_PollEvent        g_orig_sdl_poll = NULL;
static PFN_SDL_GetKeyboardState g_orig_sdl_kbd = NULL;
static uint8_t                  g_synth_keys[512];
static uint8_t                  g_merged_keys[512];
static TZ_SDL_Event             g_ev_queue[MAX_SYNTH_EVS];
static int                      g_ev_head = 0;
static int                      g_ev_tail = 0;
static int                      g_held_scancode = -1;
static DWORD                    g_hold_until_tick = 0;

/* Virtual Xbox 360 gamepad state (injected via our own xinput1_3.dll!) */
static WORD                     g_pad_buttons = 0;
static BYTE                     g_pad_lt = 0;
static BYTE                     g_pad_rt = 0;
static SHORT                    g_pad_lx = 0;
static SHORT                    g_pad_ly = 0;
static DWORD                    g_pad_until_tick = 0;
static DWORD                    g_pad_packet = 1;
static bool                     g_pad_busy = false;
static bool                     g_force_pad_mode = false;

/* Game-state flag array (0x02130308) and the 60 Hz tick clock the game keeps (site 0x0077c831) */
#define GS_FLAG_COUNT 37
static uint8_t  g_prev_flags[GS_FLAG_COUNT];
static uint32_t g_frame_count = 0;
static int64_t  g_clock_start_qpc = 0;

/* FPS telemetry */
static DWORD g_fps_window_start = 0;
static int   g_fps_window_frames = 0;
static float g_measured_fps = 0.0f;

static int scancode_to_sym(int sc)
{
    switch (sc)
    {
    case 40: return 13;         /* Return */
    case 41: return 27;         /* Escape */
    case 43: return 9;          /* Tab */
    case 44: return ' ';        /* Space */
    case 79: return 0x4000004F; /* Right */
    case 80: return 0x40000050; /* Left */
    case 81: return 0x40000051; /* Down */
    case 82: return 0x40000052; /* Up */
    case 26: return 'w';
    case 4:  return 'a';
    case 22: return 's';
    case 7:  return 'd';
    case 8:  return 'e';
    case 16: return 'm';
    default: return sc;
    }
}

/* Pseudo button bits for the analog triggers */
#define PAD_LT 0x10000
#define PAD_RT 0x20000

static int parse_pad_button(const char *s)
{
    if (strcmp(s, "A") == 0)     return XINPUT_GAMEPAD_A;
    if (strcmp(s, "B") == 0)     return XINPUT_GAMEPAD_B;
    if (strcmp(s, "X") == 0)     return XINPUT_GAMEPAD_X;
    if (strcmp(s, "Y") == 0)     return XINPUT_GAMEPAD_Y;
    if (strcmp(s, "START") == 0) return XINPUT_GAMEPAD_START;
    if (strcmp(s, "BACK") == 0)  return XINPUT_GAMEPAD_BACK;
    if (strcmp(s, "UP") == 0)    return XINPUT_GAMEPAD_DPAD_UP;
    if (strcmp(s, "DOWN") == 0)  return XINPUT_GAMEPAD_DPAD_DOWN;
    if (strcmp(s, "LEFT") == 0)  return XINPUT_GAMEPAD_DPAD_LEFT;
    if (strcmp(s, "RIGHT") == 0) return XINPUT_GAMEPAD_DPAD_RIGHT;
    if (strcmp(s, "LB") == 0)    return XINPUT_GAMEPAD_LEFT_SHOULDER;
    if (strcmp(s, "RB") == 0)    return XINPUT_GAMEPAD_RIGHT_SHOULDER;
    if (strcmp(s, "LS") == 0)    return XINPUT_GAMEPAD_LEFT_THUMB;
    if (strcmp(s, "RS") == 0)    return XINPUT_GAMEPAD_RIGHT_THUMB;
    if (strcmp(s, "LT") == 0)    return PAD_LT;
    if (strcmp(s, "RT") == 0)    return PAD_RT;
    return 0;
}

bool autotest_fill_xinput_state(DWORD user_index, void *p_xinput_state)
{
    if (!g_active || user_index != 0 || !p_xinput_state)
        return false;
    XINPUT_STATE *st = (XINPUT_STATE *)p_xinput_state;
    memset(st, 0, sizeof(*st));
    st->dwPacketNumber = g_pad_packet;
    st->Gamepad.wButtons = g_pad_buttons;
    st->Gamepad.bLeftTrigger = g_pad_lt;
    st->Gamepad.bRightTrigger = g_pad_rt;
    st->Gamepad.sThumbLX = g_pad_lx;
    st->Gamepad.sThumbLY = g_pad_ly;
    return true;
}

static void push_synth_key_event(int scancode, bool down)
{
    int next = (g_ev_tail + 1) % MAX_SYNTH_EVS;
    if (next == g_ev_head)
        return;

    TZ_SDL_Event *ev = &g_ev_queue[g_ev_tail];
    memset(ev, 0, sizeof(*ev));
    ev->type      = down ? 0x300u : 0x301u;
    ev->timestamp = GetTickCount();
    ev->windowID  = 1;
    ev->state     = down ? 1 : 0;
    ev->scancode  = scancode;
    ev->sym       = scancode_to_sym(scancode);
    g_ev_tail = next;

    if (scancode >= 0 && scancode < 512)
        g_synth_keys[scancode] = down ? 1 : 0;
}

static int __cdecl hook_sdl_poll_event(TZ_SDL_Event *ev)
{
    if (g_ev_head != g_ev_tail)
    {
        if (ev)
            *ev = g_ev_queue[g_ev_head];
        g_ev_head = (g_ev_head + 1) % MAX_SYNTH_EVS;
        return 1;
    }
    return g_orig_sdl_poll ? g_orig_sdl_poll(ev) : 0;
}

static const uint8_t * __cdecl hook_sdl_get_kbd(int *numkeys)
{
    int n = 512;
    const uint8_t *real_keys = g_orig_sdl_kbd ? g_orig_sdl_kbd(&n) : NULL;
    if (n > 512) n = 512;
    if (numkeys) *numkeys = n;

    for (int i = 0; i < n; i++)
        g_merged_keys[i] = (real_keys ? real_keys[i] : 0) | g_synth_keys[i];
    return g_merged_keys;
}

static void try_hook_sdl(void)
{
    if (g_sdl_hooked)
        return;

    HMODULE h_sdl = GetModuleHandleA("SDL2.dll");
    if (!h_sdl)
        return;

    void *p_poll = (void *)GetProcAddress(h_sdl, "SDL_PollEvent");
    void *p_kbd  = (void *)GetProcAddress(h_sdl, "SDL_GetKeyboardState");

    bool ok1 = sdl_hook_dynapi(p_poll, (void *)(uintptr_t)hook_sdl_poll_event, (void **)&g_orig_sdl_poll);
    bool ok2 = sdl_hook_dynapi(p_kbd,  (void *)(uintptr_t)hook_sdl_get_kbd,    (void **)&g_orig_sdl_kbd);
    g_sdl_hooked = true;
    tz_log("autotest: hooked SDL2 dynapi (PollEvent=%d, GetKeyboardState=%d)", (int)ok1, (int)ok2);
}

static void save_bmp_halfres(const char *path, const uint8_t *src_bits, int pitch, int w, int h)
{
    /* Downscale 2x (e.g. 3440x1440 -> 1720x720) for fast, crisp inspection */
    int dw = w / 2;
    int dh = h / 2;
    if (dw <= 0 || dh <= 0) return;

    int row_bytes = (dw * 3 + 3) & ~3;
    uint32_t img_size = (uint32_t)(row_bytes * dh);
    uint32_t file_size = 54u + img_size;

    uint8_t hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &file_size, 4);
    uint32_t off = 54;
    memcpy(hdr + 10, &off, 4);
    uint32_t bih = 40;
    memcpy(hdr + 14, &bih, 4);
    int32_t bw = dw, bh = -dh; /* top-down BMP */
    memcpy(hdr + 18, &bw, 4);
    memcpy(hdr + 22, &bh, 4);
    uint16_t planes = 1, bpp = 24;
    memcpy(hdr + 26, &planes, 2);
    memcpy(hdr + 28, &bpp, 2);
    memcpy(hdr + 34, &img_size, 4);

    HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
    {
        tz_log("autotest: failed to create %s (err=%lu)", path, GetLastError());
        return;
    }

    DWORD written = 0;
    WriteFile(f, hdr, sizeof(hdr), &written, NULL);

    uint8_t *row_buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)row_bytes);
    if (row_buf)
    {
        memset(row_buf, 0, (SIZE_T)row_bytes);
        for (int y = 0; y < dh; y++)
        {
            const uint8_t *srow = src_bits + (size_t)(y * 2) * (size_t)pitch;
            for (int x = 0; x < dw; x++)
            {
                const uint8_t *px = srow + (size_t)(x * 2) * 4; /* D3DFMT_X8R8G8B8 / A8R8G8B8 = BGRA */
                row_buf[x * 3 + 0] = px[0];
                row_buf[x * 3 + 1] = px[1];
                row_buf[x * 3 + 2] = px[2];
            }
            WriteFile(f, row_buf, (DWORD)row_bytes, &written, NULL);
        }
        HeapFree(GetProcessHeap(), 0, row_buf);
    }
    CloseHandle(f);
    tz_log("autotest: saved screenshot %s (%dx%d)", path, dw, dh);
}

static int WINAPI hook_message_box_a(HWND wnd, LPCSTR text, LPCSTR caption, UINT type)
{
    (void)wnd;
    tz_log("autotest: intercepted MessageBoxA [%s]: %s (type=0x%X)",
           caption ? caption : "", text ? text : "", type);
    return IDOK;
}

static int WINAPI hook_message_box_w(HWND wnd, LPCWSTR text, LPCWSTR caption, UINT type)
{
    (void)wnd;
    char cap_a[128] = {0}, txt_a[512] = {0};
    if (caption) WideCharToMultiByte(CP_UTF8, 0, caption, -1, cap_a, sizeof(cap_a) - 1, NULL, NULL);
    if (text)    WideCharToMultiByte(CP_UTF8, 0, text, -1, txt_a, sizeof(txt_a) - 1, NULL, NULL);
    tz_log("autotest: intercepted MessageBoxW [%s]: %s (type=0x%X)", cap_a, txt_a, type);
    return IDOK;
}

static void hook_headless_msgboxes(void)
{
    HMODULE h_u32 = GetModuleHandleA("user32.dll");
    if (!h_u32) h_u32 = LoadLibraryA("user32.dll");
    if (!h_u32) return;
    void *pA = (void *)GetProcAddress(h_u32, "MessageBoxA");
    void *pW = (void *)GetProcAddress(h_u32, "MessageBoxW");
    if (pA) mem_install_jmp(pA, (void *)(uintptr_t)hook_message_box_a, 5);
    if (pW) mem_install_jmp(pW, (void *)(uintptr_t)hook_message_box_w, 5);
}

static void capture_backbuffer(void *dev, const char *filename)
{
    void **vt = *(void ***)dev;
    PFN_GetBB           fn_get_bb  = (PFN_GetBB)(uintptr_t)vt[18];
    PFN_CreateOffscreen fn_mk_surf = (PFN_CreateOffscreen)(uintptr_t)vt[36];
    PFN_GetRTData       fn_get_rtd = (PFN_GetRTData)(uintptr_t)vt[32];

    void *bb = NULL;
    if (fn_get_bb(dev, 0, 0, 0, &bb) != S_OK || !bb)
    {
        tz_log("autotest: GetBackBuffer failed");
        return;
    }

    void **bb_vt = *(void ***)bb;
    TZ_D3DSURFACE_DESC desc;
    memset(&desc, 0, sizeof(desc));
    if (((PFN_SurfGetDesc)(uintptr_t)bb_vt[12])(bb, &desc) == S_OK && desc.Width > 0 && desc.Height > 0)
    {
        void *sys = NULL;
        if (fn_mk_surf(dev, desc.Width, desc.Height, desc.Format, TZ_D3DPOOL_SYSTEMMEM, &sys, NULL) == S_OK && sys)
        {
            if (fn_get_rtd(dev, bb, sys) == S_OK)
            {
                void **sys_vt = *(void ***)sys;
                TZ_D3DLOCKED_RECT lr;
                memset(&lr, 0, sizeof(lr));
                if (((PFN_SurfLockRect)(uintptr_t)sys_vt[13])(sys, &lr, NULL, TZ_D3DLOCK_READONLY) == S_OK && lr.pBits)
                {
                    char full_path[MAX_PATH + 140];
                    snprintf(full_path, sizeof(full_path), "%s\\%s", g_out_dir, filename);
                    save_bmp_halfres(full_path, (const uint8_t *)lr.pBits, lr.Pitch, (int)desc.Width, (int)desc.Height);
                    ((PFN_SurfUnlockRect)(uintptr_t)sys_vt[14])(sys);
                }
            }
            else
            {
                tz_log("autotest: GetRenderTargetData failed");
            }
            ((PFN_Rel)(uintptr_t)(*(void ***)sys)[2])(sys);
        }
        else
        {
            tz_log("autotest: CreateOffscreenPlainSurface failed (fmt=%lu %ux%u)", desc.Format, desc.Width, desc.Height);
        }
    }

    ((PFN_Rel)(uintptr_t)bb_vt[2])(bb);
}

/* --- Frame recorder: each presented frame scaled down on the GPU and read back a few frames later, so
 * the game keeps its speed, plus one CSV row per frame --- */
#define REC_W    430
#define REC_H    180
#define REC_RING 4

static bool   g_rec_on = false;
static void  *g_rec_rt[REC_RING], *g_rec_sys[REC_RING];
static HANDLE g_rec_raw = INVALID_HANDLE_VALUE;
static FILE  *g_rec_csv = NULL;
static uint32_t g_rec_n = 0;

typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateRT)(void *dev, UINT w, UINT h, DWORD fmt, DWORD ms, DWORD msq, BOOL lockable, void **ppSurf, HANDLE *pShared);
typedef HRESULT (STDMETHODCALLTYPE *PFN_StretchRect)(void *dev, void *src, const RECT *sr, void *dst, const RECT *dr, DWORD filter);

static void record_start(void *dev)
{
    void **vt = *(void ***)dev;
    for (int i = 0; i < REC_RING; i++)
    {
        if (!g_rec_rt[i] &&
            (((PFN_CreateRT)(uintptr_t)vt[28])(dev, REC_W, REC_H, 22, 0, 0, FALSE, &g_rec_rt[i], NULL) != S_OK ||
             ((PFN_CreateOffscreen)(uintptr_t)vt[36])(dev, REC_W, REC_H, 22, TZ_D3DPOOL_SYSTEMMEM, &g_rec_sys[i], NULL) != S_OK))
        {
            tz_log("autotest: record: cannot create surfaces");
            return;
        }
    }
    char path[MAX_PATH + 32];
    snprintf(path, sizeof(path), "%s\\record.raw", g_out_dir);
    g_rec_raw = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    snprintf(path, sizeof(path), "%s\\record.csv", g_out_dir);
    g_rec_csv = fopen(path, "w");
    if (g_rec_raw == INVALID_HANDLE_VALUE || !g_rec_csv)
        return;
    fprintf(g_rec_csv, "n,t_ms,main_frame,ticks,frame_ticks,flags\n");
    g_rec_n = 0;
    g_rec_on = true;
}

static void record_read_back(void *dev, int i)
{
    void **vt = *(void ***)dev;
    void **svt = *(void ***)g_rec_sys[i];
    TZ_D3DLOCKED_RECT lr = { 0, NULL };
    DWORD written;
    static uint8_t frame[REC_W * REC_H * 4];
    if (((PFN_GetRTData)(uintptr_t)vt[32])(dev, g_rec_rt[i], g_rec_sys[i]) == S_OK &&
        ((PFN_SurfLockRect)(uintptr_t)svt[13])(g_rec_sys[i], &lr, NULL, TZ_D3DLOCK_READONLY) == S_OK)
    {
        for (int y = 0; y < REC_H; y++)
            memcpy(frame + y * REC_W * 4, (uint8_t *)lr.pBits + y * lr.Pitch, REC_W * 4);
        ((PFN_SurfUnlockRect)(uintptr_t)svt[14])(g_rec_sys[i]);
    }
    WriteFile(g_rec_raw, frame, sizeof(frame), &written, NULL);
}

static void record_frame(void *dev)
{
    void **vt = *(void ***)dev;
    void *bb = NULL;
    int i = (int)(g_rec_n % REC_RING);
    if (g_rec_n >= REC_RING)
        record_read_back(dev, i);
    if (((PFN_GetBB)(uintptr_t)vt[18])(dev, 0, 0, 0, &bb) == S_OK && bb)
    {
        ((PFN_StretchRect)(uintptr_t)vt[34])(dev, bb, NULL, g_rec_rt[i], NULL, 2 /* linear */);
        ((PFN_Rel)(uintptr_t)(*(void ***)bb)[2])(bb);
    }
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    volatile uint8_t *gs = (volatile uint8_t *)mem_rebase(0x02130308u);
    char flags[GS_FLAG_COUNT + 1];
    for (int k = 0; k < GS_FLAG_COUNT; k++) flags[k] = gs[k] ? '1' : '0';
    flags[GS_FLAG_COUNT] = '\0';
    fprintf(g_rec_csv, "%u,%.3f,%u,%u,%.3f,f%s\n", g_rec_n,
            (double)(now.QuadPart - g_clock_start_qpc) * 1000.0 / (double)freq.QuadPart, g_frame_count,
            (unsigned)fps_logic_ticks(), fps_frame_ticks(), flags);
    g_rec_n++;
}

static void record_stop(void)
{
    if (!g_rec_on)
        return;
    g_rec_on = false;
    CloseHandle(g_rec_raw);
    fclose(g_rec_csv);
    tz_log("autotest: recorded %u frames (the last %d are not in the file)", g_rec_n, REC_RING);
}

static char g_language[8];

static const char * __cdecl hook_get_language(void)
{
    return g_language;
}

static void parse_script(const char *script_path)
{
    HANDLE f = CreateFileA(script_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
    {
        tz_log("autotest: cannot open script %s", script_path);
        return;
    }

    static char buf[32768];
    DWORD nread = 0;
    ReadFile(f, buf, sizeof(buf) - 1, &nread, NULL);
    CloseHandle(f);
    buf[nread] = '\0';

    char *line = buf;
    while (*line && g_num_cmds < MAX_TEST_CMDS)
    {
        char *eol = strchr(line, '\n');
        if (eol) *eol = '\0';
        size_t len = strlen(line);
        if (len > 0 && line[len - 1] == '\r') line[len - 1] = '\0';

        while (*line == ' ' || *line == '\t') line++;
        if (*line != '\0' && *line != '#' && *line != ';')
        {
            TestCmd *c = &g_cmds[g_num_cmds];
            memset(c, 0, sizeof(*c));
            char op[32] = {0}, a1[128] = {0}, a2[64] = {0}, a3[64] = {0};
            int cnt = sscanf(line, "%31s %127s %63s %63s", op, a1, a2, a3);
            if (cnt >= 1)
            {
                if (strcmp(op, "wait") == 0 && cnt >= 2)
                {
                    c->type = CMD_WAIT; c->arg1 = atoi(a1); g_num_cmds++;
                }
                else if (strcmp(op, "fps") == 0 && cnt >= 2)
                {
                    /* fps <number>|display|unlimited, as FPSLimit in the INI (which is not changed) */
                    c->type = CMD_FPS;
                    if (config_parse_fps_limit(a1, &c->arg1)) g_num_cmds++;
                }
                else if (strcmp(op, "cutscenefps") == 0 && cnt >= 2)
                {
                    c->type = CMD_CUTSCENEFPS; c->arg1 = atoi(a1); g_num_cmds++;
                }
                else if (strcmp(op, "fov") == 0 && cnt >= 2)
                {
                    c->type = CMD_FOV; c->arg1 = atoi(a1); g_num_cmds++; /* percent */
                }
                else if (strcmp(op, "cutpillar") == 0 && cnt >= 2)
                {
                    c->type = CMD_CUTPILLAR; c->arg1 = atoi(a1); g_num_cmds++;
                }
                else if (strcmp(op, "waitflag") == 0 && cnt >= 4)
                {
                    /* waitflag <index> <0|1> <timeout ms> */
                    c->type = CMD_WAITFLAG; c->arg1 = atoi(a1); c->arg2 = atoi(a2); c->arg3 = atoi(a3);
                    if (c->arg1 >= 0 && c->arg1 < GS_FLAG_COUNT) g_num_cmds++;
                }
                else if (strcmp(op, "hud") == 0 && cnt >= 2)
                {
                    c->type = CMD_HUD; c->arg1 = (strcmp(a1, "centered") == 0) ? 1 : 0; g_num_cmds++;
                }
                else if (strcmp(op, "key") == 0 && cnt >= 2)
                {
                    c->type = CMD_KEY; c->arg1 = atoi(a1); c->arg2 = (cnt >= 3) ? atoi(a2) : 120; g_num_cmds++;
                }
                else if (strcmp(op, "pad") == 0 && cnt >= 2)
                {
                    c->type = CMD_PAD; c->arg1 = parse_pad_button(a1); c->arg2 = (cnt >= 3) ? atoi(a2) : 150; g_num_cmds++;
                }
                else if (strcmp(op, "stick") == 0 && cnt >= 4)
                {
                    c->type = CMD_STICK; c->arg1 = atoi(a1); c->arg2 = atoi(a2); c->arg3 = atoi(a3); g_num_cmds++;
                }
                else if (strcmp(op, "shot") == 0 && cnt >= 2)
                {
                    c->type = CMD_SHOT;
                    snprintf(c->text, sizeof(c->text), "%s", a1);
                    g_num_cmds++;
                }
                else if (strcmp(op, "stats") == 0)
                {
                    c->type = CMD_STATS;
                    snprintf(c->text, sizeof(c->text), "%s", cnt >= 2 ? a1 : "check");
                    g_num_cmds++;
                }
                else if (strcmp(op, "padmode") == 0 && cnt >= 2)
                {
                    c->type = CMD_PADMODE; c->arg1 = atoi(a1); g_num_cmds++;
                }
                else if (strcmp(op, "autopad") == 0 && cnt >= 2)
                {
                    /* Applies to the whole run: the scheme is selected on the first frame.
                     * Scripts that walk with the keyboard need it off. */
                    g_cfg.auto_select_controller = atoi(a1) != 0;
                }
                else if (strcmp(op, "language") == 0 && cnt >= 2)
                {
                    /* Applies to the whole run: FRA, DEU, ... as in the game's LANG folder, in place of
                     * the language Steam reports (0x0095e330) */
                    snprintf(g_language, sizeof(g_language), "%s", a1);
                    mem_install_jmp((void *)mem_rebase(0x0095e330u), (void *)(uintptr_t)hook_get_language, 5);
                }
                else if (strcmp(op, "vsync") == 0 && cnt >= 2)
                {
                    /* Applies to the whole run: the device is created with it */
                    g_cfg.vsync_mode = atoi(a1) ? TZ_VSYNC_ON : TZ_VSYNC_OFF;
                }
                else if (strcmp(op, "glyphs") == 0 && cnt >= 2)
                {
                    c->type = CMD_GLYPHS; c->arg1 = atoi(a1); g_num_cmds++;
                }
                else if (strcmp(op, "record") == 0 && cnt >= 2)
                {
                    /* record 1 ... record 0: every presented frame, small, to record.raw + record.csv
                     * (see tools/find_glitches.py) */
                    c->type = CMD_RECORD; c->arg1 = atoi(a1); g_num_cmds++;
                }
                else if (strcmp(op, "textscroll") == 0 && cnt >= 3)
                {
                    /* textscroll <start s> <end s> [movie file]: the game's text scroller with placeholder text */
                    c->type = CMD_TEXTSCROLL; c->arg1 = atoi(a1); c->arg2 = atoi(a2);
                    snprintf(c->text, sizeof(c->text), "%s", a3);
                    g_num_cmds++;
                }
                else if (strcmp(op, "lua") == 0 && cnt >= 2)
                {
                    /* lua <file>: run a Lua file inside the game (see "Lua probe" below); the file is
                     * looked up next to the script */
                    c->type = CMD_LUA;
                    snprintf(c->text, sizeof(c->text), "%s", a1);
                    g_num_cmds++;
                }
                else if (strcmp(op, "luawait") == 0 && cnt >= 2)
                {
                    /* luawait <timeout ms>: until every Lua probe has returned */
                    c->type = CMD_LUAWAIT; c->arg1 = atoi(a1); g_num_cmds++;
                }
                else if (strcmp(op, "exit") == 0)
                {
                    c->type = CMD_EXIT; g_num_cmds++;
                }
            }
        }

        if (!eol) break;
        line = eol + 1;
    }

    tz_log("autotest: loaded %d commands from %s", g_num_cmds, script_path);
}

static char g_script_dir[MAX_PATH];

/*
 * Test saves (TZ_AUTOTEST_SAVE, run_test.sh SAVE=...).
 *
 * The game reads its saves through Steam's ISteamRemoteStorage, which only lists the files Steam itself
 * put in the save folder: a file added there by hand never shows up in the load list, and the player's
 * own saves are not ours to replace. So while a test save is set, every read of a .to12sav file returns
 * the test save's bytes instead: each slot of the load list is the test save, whichever one is picked.
 * SteamRemoteStorage() is the import at 0x00cb28b8 (null until Steam is initialised); FileRead(name,
 * data, size) is entry 1 of the interface's table (the game calls it as [vtable+4], e.g. at 0x00528xxx).
 */
typedef void *(__cdecl *PFN_SteamRemoteStorage)(void);
typedef int32_t (__attribute__((thiscall)) *PFN_SteamFileRead)(void *self, const char *name, void *data, int32_t size);

static char              g_test_save[MAX_PATH];
static bool              g_test_save_hooked = false;
static PFN_SteamFileRead g_orig_file_read = NULL;

static int32_t __attribute__((thiscall)) hook_steam_file_read(void *self, const char *name, void *data, int32_t size)
{
    size_t len = name ? strlen(name) : 0;
    if (len > 8 && _stricmp(name + len - 8, ".to12sav") == 0 && data && size > 0)
    {
        HANDLE f = CreateFileA(g_test_save, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (f != INVALID_HANDLE_VALUE)
        {
            DWORD got = 0;
            ReadFile(f, data, (DWORD)size, &got, NULL);
            CloseHandle(f);
            tz_log("autotest: %s read as the test save (%lu bytes)", name, (unsigned long)got);
            return (int32_t)got;
        }
        tz_log("autotest: WARNING - cannot open the test save %s", g_test_save);
    }
    return g_orig_file_read(self, name, data, size);
}

static void try_hook_test_save(void)
{
    PFN_SteamRemoteStorage get = *(PFN_SteamRemoteStorage *)mem_rebase(0x00cb28b8u);
    void *storage = get ? get() : NULL;
    if (!storage)
        return;

    void **table = *(void ***)storage;
    void *hook = (void *)(uintptr_t)hook_steam_file_read;
    g_orig_file_read = (PFN_SteamFileRead)(uintptr_t)table[1];
    g_test_save_hooked = true; /* one attempt */
    if (mem_write(&table[1], &hook, sizeof(hook), false))
        tz_log("autotest: every save slot reads as the test save %s", g_test_save);
    else
        tz_log("autotest: WARNING - could not hook Steam's FileRead, the test save is not used");
}

void autotest_init(void)
{
    char script_path[MAX_PATH] = {0};
    DWORD n = GetEnvironmentVariableA("TZ_AUTOTEST_SCRIPT", script_path, sizeof(script_path));
    if (n == 0 || n >= sizeof(script_path))
        return;

    DWORD dn = GetEnvironmentVariableA("TZ_AUTOTEST_DIR", g_out_dir, sizeof(g_out_dir));
    if (dn == 0 || dn >= sizeof(g_out_dir))
        snprintf(g_out_dir, sizeof(g_out_dir), "%s", tz_get_dll_dir());

    snprintf(g_script_dir, sizeof(g_script_dir), "%s", script_path);
    char *slash = strrchr(g_script_dir, '\\');
    if (slash)
        slash[1] = '\0';

    DWORD sn = GetEnvironmentVariableA("TZ_AUTOTEST_SAVE", g_test_save, sizeof(g_test_save));
    if (sn == 0 || sn >= sizeof(g_test_save))
        g_test_save[0] = '\0';

    g_active = true;
    memset(g_synth_keys, 0, sizeof(g_synth_keys));
    hook_headless_msgboxes();
    parse_script(script_path);
}

bool autotest_is_active(void)
{
    return g_active;
}

const char *autotest_out_dir(void)
{
    return g_out_dir;
}

static uint32_t script_clock_ms(void)
{
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    if (g_clock_start_qpc == 0)
        g_clock_start_qpc = now.QuadPart;
    return (uint32_t)((now.QuadPart - g_clock_start_qpc) * 1000 / freq.QuadPart);
}

static uint32_t playtime_ticks(void)
{
    return *(volatile uint32_t *)mem_rebase(0x02130808u);
}

/* Log every game-state flag edge with the wall clock, the game's tick clock and the frame number,
 * so segment durations and game-time/wall-time ratios can be compared between runs */
static void log_flag_changes(void)
{
    volatile uint8_t *gs = (volatile uint8_t *)mem_rebase(0x02130308u);
    for (int i = 0; i < GS_FLAG_COUNT; i++)
    {
        uint8_t v = gs[i];
        if (v == g_prev_flags[i])
            continue;
        g_prev_flags[i] = v;
        tz_log("autotest: FLAG %d=%d t=%u ticks=%u frame=%u",
               i, (int)v, script_clock_ms(), playtime_ticks(), g_frame_count);
    }
}

/*
 * The game's text scroller (object at [0x021307c8]), started without any of the game's text: its list of
 * lines (+0x78) is filled with placeholders and it is put in the state (+0x10 = 3) where it reads them.
 * The start and end times are in seconds; a movie name makes it scroll along with that movie.
 */
#define SCROLL_LINES 40
#define SCROLL_READ  3
#define SCROLL_MOVES 5

typedef struct {
    union { char text[16]; const char *ptr; } u;
    uint32_t size;
    uint32_t capacity;
    uint32_t pad;
} TZ_GameString; /* the game's std::string: 0x1c bytes, text over 15 characters is at ptr */

static volatile LONG g_scroll_request = 0;
static int           g_scroll_start_s = 0;
static int           g_scroll_end_s   = 0;
static char          g_scroll_movie[64];

static void scroll_add_line(uint8_t *obj, const char *text)
{
    TZ_GameString str;
    memset(&str, 0, sizeof(str));
    str.size = (uint32_t)strlen(text);
    str.capacity = str.size < 16 ? 15 : str.size;
    if (str.size < 16)
        memcpy(str.u.text, text, str.size + 1);
    else
        str.u.ptr = text;

    /* vector<string>::push_back (0x004807d0): ECX = string, EDI = vector */
    uint32_t fn = (uint32_t)mem_rebase(0x004807d0u);
    TZ_GameString *arg = &str;
    __asm__ __volatile__("call *%%eax" : "+a"(fn), "+c"(arg) : "D"(obj + 0x78) : "edx", "memory", "cc");
}

static void scroll_start(uint8_t *obj)
{
    char line[96];
    snprintf(line, sizeof(line), "<Credit start=%d end=%d back_latency=1 play_bgm=-1 stop_bgm=-1/>",
             g_scroll_start_s, g_scroll_end_s);
    scroll_add_line(obj, line);
    for (int i = 1; i <= SCROLL_LINES; i++)
    {
        snprintf(line, sizeof(line), "Line %d", i);
        scroll_add_line(obj, line);
    }

    /* string::assign (0x00409670): the movie to play, empty for none */
    typedef void *(__attribute__((thiscall)) *PFN_Assign)(void *str, const char *text, uint32_t len);
    PFN_Assign assign = (PFN_Assign)mem_rebase(0x00409670u);
    assign(obj + 0x5c, g_scroll_movie, (uint32_t)strlen(g_scroll_movie));

    *(volatile uint32_t *)(obj + 0x10) = SCROLL_READ;
}

/* Main thread, every frame: starts the scroller on request, and logs its speed once when it ends */
static void scroll_on_frame(void)
{
    static bool   placed = false, moving = false; /* lines have a position; it has changed */
    static double t_first, t_last, t_window, slowest, fastest;
    static float  y_first, y_last, y_window;
    static uint32_t frame_first;

    uint8_t *obj = *(uint8_t **)mem_rebase(0x021307c8u);
    if (!obj)
        return;
    uint32_t state = *(volatile uint32_t *)(obj + 0x10);
    if (state == 0 && InterlockedExchange(&g_scroll_request, 0))
    {
        tz_log("autotest: starting the text scroller, %d s to %d s, movie=%s", g_scroll_start_s,
               g_scroll_end_s, g_scroll_movie[0] ? g_scroll_movie : "none");
        placed = moving = false;
        scroll_start(obj);
        return;
    }

    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    double t = (double)now.QuadPart / (double)freq.QuadPart;

    /* Lines are 0x34 bytes at +0x48; +0x14 of a line is its position (x, y) */
    uint8_t *lines = *(uint8_t **)(obj + 0x48);
    const float *pos = state == SCROLL_MOVES && lines ? *(const float **)(lines + 0x14) : NULL;
    if (pos)
    {
        float y = pos[1];
        if (!placed)
        {
            placed = true;
            y_first = y;
        }
        else if (!moving && y != y_first)
        {
            moving = true;
            t_first = t_window = t_last;
            y_window = y_first;
            slowest = 1e9;
            fastest = 0.0;
            frame_first = g_frame_count;
        }
        if (moving && t - t_window >= 0.5)
        {
            double speed = (y - y_window) / (t - t_window);
            if (speed < slowest) slowest = speed;
            if (speed > fastest) fastest = speed;
            t_window = t;
            y_window = y;
        }
        y_last = y;
        t_last = t;
    }
    else if (moving && state == 0)
    {
        moving = false;
        double took = t_last - t_first;
        if (fastest == 0.0) /* over before the first half second */
            slowest = fastest = (y_last - y_first) / took;
        tz_log("autotest: text scroller moved %.1f units in %.2f s = %.2f units/s "
               "(%.2f to %.2f over half seconds), %.1f fps", y_last - y_first, took, (y_last - y_first) / took,
               slowest, fastest, (g_frame_count - frame_first) / took);
    }
}

/*
 * Lua probe (test only): runs Lua files in the game's own Lua state, on the main thread, right after the
 * frame's time has been measured. A file is the body of a function run as a coroutine that is resumed once
 * per frame. It can use everything the game's scripts can, plus the global `probe`:
 *   probe.log(fmt, ...)   one line in tz_patch.log
 *   probe.now, probe.frame   wall clock in seconds and frame number at the start of this frame
 *   probe.fps(n)          change the frame rate limit (0 = unlimited)
 *   probe.hitch(ms)       make this frame longer by sleeping once
 *   probe.shot(name)      take a screenshot
 *   probe.pad(name, ms)   hold a pad button, as the "pad" command does
 *   probe.stick(x, y, ms) hold the left stick, as the "stick" command does
 *   probe.spawn(f)        run another coroutine next to this one
 *
 * The exe has no exported Lua API and the compiler gave its functions custom calling conventions:
 *   luaL_loadbuffer (0x0085fe30): EAX = chunk name, EDX = L, stack = buffer, size; returns the status
 *   luaD_pcall      (0x00874630): EAX = L, EDX = error function (0), stack = f_call (0x00860940),
 *                                 { function, results }, saved top; returns the status
 * lua_State: +0x04 type (one byte), +0x08 top, +0x10 global state, +0x20 stack. The main thread is at +0x70
 * of the global state, a value is 16 bytes with its type at +8, and a string's length and text are at +0x0c
 * and +0x10.
 */
#define LUA_TT_STRING 4
#define LUA_TT_THREAD 8

static uint8_t *volatile g_lua        = NULL; /* main lua_State */
static volatile LONG     g_lua_busy   = 0;    /* probes requested or running */
static volatile LONG     g_lua_request = 0;
static char              g_lua_file[128];
static char              g_lua_shot[128];
static volatile LONG     g_lua_shot_request = 0;

static const char g_lua_prelude[] =
    "local p = { now = 0, frame = 0, tasks = {}, out = {} }\n"
    "rawset(_G, 'probe', p)\n"
    "local function put(s) p.out[#p.out + 1] = s end\n"
    "function p.log(f, ...)\n"
    "  local ok, s = pcall(string.format, f, ...)\n"
    "  put(' ' .. tostring(s))\n"
    "end\n"
    "function p.fps(n) put('!fps ' .. n) end\n"
    "function p.hitch(ms) put('!hitch ' .. ms) end\n"
    "function p.shot(name) put('!shot ' .. name) end\n"
    "function p.pad(name, ms) put('!pad ' .. (ms or 150) .. ' ' .. name) end\n"
    "function p.stick(x, y, ms) put(string.format('!stick %d %d %d', x, y, ms)) end\n"
    "function p.spawn(f) table.insert(p.tasks, coroutine.create(f)) end\n"
    "function p.tick(now, frame)\n"
    "  p.now, p.frame = now, frame\n"
    "  local i = 1\n"
    "  while p.tasks[i] do\n"
    "    local ok, err = coroutine.resume(p.tasks[i])\n"
    "    if not ok then p.log('ERROR %s', tostring(err)) end\n"
    "    if coroutine.status(p.tasks[i]) == 'dead' then table.remove(p.tasks, i) else i = i + 1 end\n"
    "  end\n"
    "  local s = table.concat(p.out, '\\n')\n"
    "  p.out = {}\n"
    "  return #p.tasks .. '\\n' .. s\n"
    "end\n";

void autotest_note_lua_state(void *lua_state)
{
    if (!g_active || g_lua || !lua_state)
        return;
    uint8_t *global = *(uint8_t **)((uint8_t *)lua_state + 0x10);
    uint8_t *thread = *(uint8_t **)(global + 0x70);
    if (thread[4] != LUA_TT_THREAD || *(uint8_t **)(thread + 0x10) != global)
    {
        tz_log("autotest: this does not look like a Lua state, no Lua probe");
        return;
    }
    tz_log("autotest: Lua state %p, main thread %p, OS thread %lu", lua_state, (void *)thread, GetCurrentThreadId());
    g_lua = thread;
}

/* Runs source text; returns the string it returned or its error message, valid until the next call */
static const char *lua_run(const char *name, const char *source, size_t size, bool *ok)
{
    static char result[65536];
    uint8_t *L = g_lua;
    uint32_t load_fn = (uint32_t)mem_rebase(0x0085fe30u), call_fn = (uint32_t)mem_rebase(0x00874630u);
    uint32_t f_call = (uint32_t)mem_rebase(0x00860940u);
    uint8_t **top = (uint8_t **)(L + 0x08);
    ptrdiff_t base = *top - *(uint8_t **)(L + 0x20);
    int status;
    uint32_t edx = (uint32_t)L;

    __asm__ __volatile__(
        "pushl %[size]\n\tpushl %[src]\n\tcall *%[fn]\n\taddl $8, %%esp"
        : "=a"(status), "+d"(edx)
        : "0"(name), [size] "S"(size), [src] "D"(source), [fn] "b"(load_fn)
        : "ecx", "memory", "cc");

    if (status == 0)
    {
        struct { uint8_t *func; int results; } call = { *top - 16, 1 };
        uint32_t args[3] = { f_call, (uint32_t)&call, (uint32_t)(call.func - *(uint8_t **)(L + 0x20)) };
        edx = 0;
        __asm__ __volatile__(
            "pushl 8(%%esi)\n\tpushl 4(%%esi)\n\tpushl (%%esi)\n\tcall *%[fn]\n\taddl $12, %%esp"
            : "=a"(status), "+d"(edx)
            : "0"(L), "S"(args), [fn] "b"(call_fn)
            : "ecx", "memory", "cc");
    }

    *ok = status == 0;
    result[0] = '\0';
    uint8_t *value = *top - 16;
    if (*(uint32_t *)(value + 8) == LUA_TT_STRING)
    {
        uint8_t *str = *(uint8_t **)value;
        size_t len = *(uint32_t *)(str + 0x0c);
        if (len >= sizeof(result))
            len = sizeof(result) - 1;
        memcpy(result, str + 0x10, len);
        result[len] = '\0';
    }
    *top = *(uint8_t **)(L + 0x20) + base;
    return result;
}

static void lua_start_file(void)
{
    char path[MAX_PATH + 128];
    static char source[65536];
    static const char open[] = "probe.spawn(function() ", close[] = "\nend)";
    snprintf(path, sizeof(path), "%s%s", g_script_dir, g_lua_file);

    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD size = 0;
    if (f == INVALID_HANDLE_VALUE)
    {
        tz_log("autotest: cannot open Lua file %s", path);
        return;
    }
    memcpy(source, open, sizeof(open) - 1);
    ReadFile(f, source + sizeof(open) - 1, sizeof(source) - sizeof(open) - sizeof(close), &size, NULL);
    CloseHandle(f);
    size += sizeof(open) - 1;
    memcpy(source + size, close, sizeof(close));

    bool ok;
    const char *err = lua_run(g_lua_file, source, size + sizeof(close) - 1, &ok);
    tz_log("autotest: Lua file %s %s%s", g_lua_file, ok ? "started" : "FAILED: ", ok ? "" : err);
}

/* Main thread, every frame, once the frame's time is known */
void autotest_on_frame_time(void)
{
    static bool prepared = false;
    if (!g_active || !g_lua || !g_lua_busy)
        return;

    bool ok;
    if (!prepared)
    {
        prepared = true;
        const char *err = lua_run("probe", g_lua_prelude, sizeof(g_lua_prelude) - 1, &ok);
        tz_log("autotest: Lua probe on OS thread %lu %s%s", GetCurrentThreadId(), ok ? "ready" : "FAILED: ",
               ok ? "" : err);
    }
    bool started = InterlockedExchange(&g_lua_request, 0) != 0;
    if (started)
        lua_start_file();

    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    if (g_clock_start_qpc == 0)
        g_clock_start_qpc = now.QuadPart;
    char call[96];
    int n = snprintf(call, sizeof(call), "return probe.tick(%.6f, %u)",
                     (double)(now.QuadPart - g_clock_start_qpc) / (double)freq.QuadPart, g_frame_count);
    char *line = (char *)lua_run("tick", call, (size_t)n, &ok);
    if (!ok)
    {
        tz_log("autotest: Lua probe stopped: %s", line);
        InterlockedExchange(&g_lua_busy, 0);
        return;
    }

    int running = atoi(line);
    int hitch = 0;
    line = strchr(line, '\n');
    while (line)
    {
        line++;
        char *end = strchr(line, '\n');
        if (end)
            *end = '\0';
        if (line[0] == ' ')
            tz_log("probe:%s", line);
        else if (strncmp(line, "!fps ", 5) == 0)
            fps_set_limit(atoi(line + 5));
        else if (strncmp(line, "!hitch ", 7) == 0)
            hitch = atoi(line + 7);
        else if (strncmp(line, "!pad ", 5) == 0)
        {
            int ms = atoi(line + 5);
            const char *name = strchr(line + 5, ' ');
            int buttons = name ? parse_pad_button(name + 1) : 0;
            g_pad_buttons = (WORD)(buttons & 0xFFFF);
            g_pad_lt = (buttons & PAD_LT) ? 255 : 0;
            g_pad_rt = (buttons & PAD_RT) ? 255 : 0;
            g_pad_packet++;
            g_pad_busy = true;
            g_pad_until_tick = GetTickCount() + (DWORD)ms;
        }
        else if (strncmp(line, "!stick ", 7) == 0)
        {
            int x = 0, y = 0, ms = 0;
            if (sscanf(line + 7, "%d %d %d", &x, &y, &ms) == 3)
            {
                g_pad_lx = (SHORT)x;
                g_pad_ly = (SHORT)y;
                g_pad_packet++;
                g_pad_busy = true;
                g_pad_until_tick = GetTickCount() + (DWORD)ms;
            }
        }
        else if (strncmp(line, "!shot ", 6) == 0)
        {
            snprintf(g_lua_shot, sizeof(g_lua_shot), "%s", line + 6);
            InterlockedExchange(&g_lua_shot_request, 1);
        }
        line = end;
    }
    if (hitch > 0)
        Sleep((DWORD)hitch);
    if (running == 0 && !g_lua_request)
        InterlockedExchange(&g_lua_busy, 0);
}

void autotest_on_frame(void)
{
    if (!g_active)
        return;
    g_frame_count++;
    scroll_on_frame();
    log_flag_changes();
    if (!g_sdl_hooked)
        try_hook_sdl();
    if (g_test_save[0] && !g_test_save_hooked)
        try_hook_test_save();
}

void autotest_on_present(void *d3d_device, uint32_t bb_w, uint32_t bb_h)
{
    (void)bb_w; (void)bb_h;
    if (!g_active)
        return;

    DWORD now = GetTickCount();

    /* Track real FPS */
    if (g_fps_window_start == 0)
        g_fps_window_start = now;
    g_fps_window_frames++;
    DWORD dt_ms = now - g_fps_window_start;
    if (dt_ms >= 500)
    {
        g_measured_fps = (float)g_fps_window_frames * 1000.0f / (float)dt_ms;
        g_fps_window_start = now;
        g_fps_window_frames = 0;
    }

    /* Release held synthetic key or gamepad input when timer expires */
    if (g_held_scancode >= 0 && now >= g_hold_until_tick)
    {
        push_synth_key_event(g_held_scancode, false);
        g_held_scancode = -1;
    }
    if (g_pad_busy && now >= g_pad_until_tick)
    {
        g_pad_buttons = 0;
        g_pad_lt = g_pad_rt = 0;
        g_pad_lx = 0;
        g_pad_ly = 0;
        g_pad_packet++;
        g_pad_busy = false;
    }

    if (g_rec_on)
        record_frame(d3d_device);

    if (g_force_pad_mode)
    {
        /* The control scheme the player would pick in Settings, without touching TOZ.cfg */
        pad_scheme_select_controller();
    }

    if (InterlockedExchange(&g_lua_shot_request, 0))
        capture_backbuffer(d3d_device, g_lua_shot);

    if (g_cur_cmd >= g_num_cmds)
        return;

    TestCmd *c = &g_cmds[g_cur_cmd];
    if (!g_cmd_started)
    {
        g_cmd_started = true;
        g_cmd_start_tick = now;

        switch (c->type)
        {
        case CMD_WAIT:
            break;
        case CMD_FPS:
            fps_set_limit(c->arg1);
            g_cur_cmd++; g_cmd_started = false;
            return;
        case CMD_CUTSCENEFPS:
            g_cfg.cutscene_fps = c->arg1;
            g_cur_cmd++; g_cmd_started = false;
            return;
        case CMD_FOV:
            g_cfg.fov_multiplier = (float)c->arg1 / 100.0f;
            g_cur_cmd++; g_cmd_started = false;
            return;
        case CMD_CUTPILLAR:
            g_cfg.cutscene_pillarbox = (c->arg1 != 0);
            g_cur_cmd++; g_cmd_started = false;
            return;
        case CMD_WAITFLAG:
            break;
        case CMD_HUD:
            ultrawide_set_hud_mode((TzHudMode)c->arg1);
            g_cur_cmd++; g_cmd_started = false;
            return;
        case CMD_PADMODE:
            g_force_pad_mode = (c->arg1 != 0);
            g_cur_cmd++; g_cmd_started = false;
            return;
        case CMD_GLYPHS:
            g_cfg.dualsense_glyphs = c->arg1;
            g_cur_cmd++; g_cmd_started = false;
            return;
        case CMD_KEY:
            push_synth_key_event(c->arg1, true);
            g_held_scancode = c->arg1;
            g_hold_until_tick = now + (DWORD)c->arg2;
            break;
        case CMD_PAD:
            g_pad_buttons = (WORD)(c->arg1 & 0xFFFF);
            g_pad_lt = (c->arg1 & PAD_LT) ? 255 : 0;
            g_pad_rt = (c->arg1 & PAD_RT) ? 255 : 0;
            g_pad_packet++;
            g_pad_busy = true;
            g_pad_until_tick = now + (DWORD)c->arg2;
            break;
        case CMD_STICK:
            g_pad_lx = (SHORT)c->arg1;
            g_pad_ly = (SHORT)c->arg2;
            g_pad_packet++;
            g_pad_busy = true;
            g_pad_until_tick = now + (DWORD)c->arg3;
            break;
        case CMD_SHOT:
            capture_backbuffer(d3d_device, c->text);
            g_cur_cmd++; g_cmd_started = false;
            return;
        case CMD_STATS:
        {
            volatile uint8_t *gs = (volatile uint8_t *)mem_rebase(0x02130308u);
            char active_gs[160] = {0};
            size_t pos = 0;
            for (int i = 0; i <= 36; i++)
            {
                if (gs[i] && pos + 8 < sizeof(active_gs))
                    pos += (size_t)snprintf(active_gs + pos, sizeof(active_gs) - pos, "%s%d", pos ? "," : "", i);
            }
            tz_log("autotest: STATS[%s] fps=%.1f limit=%d inCutscene=%d menuPillar=%d gs=[%s] t=%u ticks=%u frame=%u",
                   c->text, g_measured_fps, g_cfg.fps_limit,
                   (int)fps_is_in_cutscene(), (int)ultrawide_is_menu_pillarbox_active(), active_gs,
                   script_clock_ms(), playtime_ticks(), g_frame_count);
            g_cur_cmd++; g_cmd_started = false;
            return;
        }
        case CMD_RECORD:
            if (c->arg1)
                record_start(d3d_device);
            else
                record_stop();
            g_cur_cmd++; g_cmd_started = false;
            return;
        case CMD_TEXTSCROLL:
            g_scroll_start_s = c->arg1;
            g_scroll_end_s   = c->arg2;
            snprintf(g_scroll_movie, sizeof(g_scroll_movie), "%.63s", c->text);
            InterlockedExchange(&g_scroll_request, 1);
            g_cur_cmd++; g_cmd_started = false;
            return;
        case CMD_LUA:
            snprintf(g_lua_file, sizeof(g_lua_file), "%.127s", c->text);
            InterlockedExchange(&g_lua_request, 1);
            InterlockedExchange(&g_lua_busy, 1);
            g_cur_cmd++; g_cmd_started = false;
            return;
        case CMD_LUAWAIT:
            break;
        case CMD_EXIT:
            tz_log("autotest: script complete, asking the game to quit");
            /* The game's own quit flag, checked by its main loop at 0x0095c17c (menu Quit sets it at
             * 0x0065ef27). ExitProcess from here, the render thread, crashed in the game's teardown. */
            *(volatile uint8_t *)mem_rebase(0x021308d1u) = 1;
            break;
        }
    }

    if (c->type == CMD_WAIT && (now - g_cmd_start_tick) >= (DWORD)c->arg1)
    {
        g_cur_cmd++;
        g_cmd_started = false;
    }
    else if (c->type == CMD_WAITFLAG)
    {
        bool set = ((volatile uint8_t *)mem_rebase(0x02130308u))[c->arg1] != 0;
        bool timed_out = (now - g_cmd_start_tick) >= (DWORD)c->arg3;
        if (set == (c->arg2 != 0) || timed_out)
        {
            if (timed_out)
                tz_log("autotest: waitflag %d=%d TIMED OUT", c->arg1, c->arg2);
            g_cur_cmd++;
            g_cmd_started = false;
        }
    }
    else if (c->type == CMD_LUAWAIT)
    {
        bool timed_out = (now - g_cmd_start_tick) >= (DWORD)c->arg1;
        if (!g_lua_busy || timed_out)
        {
            if (timed_out)
                tz_log("autotest: luawait TIMED OUT");
            g_cur_cmd++;
            g_cmd_started = false;
        }
    }
    else if (c->type == CMD_EXIT && (now - g_cmd_start_tick) >= 8000)
    {
        tz_log("autotest: the game ignored the quit request, terminating");
        TerminateProcess(GetCurrentProcess(), 0);
    }
    else if (c->type == CMD_KEY && g_held_scancode < 0)
    {
        g_cur_cmd++;
        g_cmd_started = false;
    }
    else if ((c->type == CMD_PAD || c->type == CMD_STICK) && !g_pad_busy)
    {
        g_cur_cmd++;
        g_cmd_started = false;
    }
}
