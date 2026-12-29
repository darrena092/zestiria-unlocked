/*
 * Zestiria Unlocked - High-FPS Timing & Frame Limiter Engine
 *
 * Key discoveries from Tales of Zestiria.exe:
 *  - 0x0094e720 (calcFrameTime): reads time-scale stack at 0x0213e95c under CS 0x0213e940,
 *    writes updateTime1 (0x021308b0), updateTime2 (0x0213089c), rawFrameTime (0x021308c4),
 *    scaledFrameTime (0x021308c0).
 *  - 0x0094e427 (Bullet Physics): clamps fixedTimeStep >= [0x00d562d8] (only 1 xref).
 *  - 0x00990f40 (render-thread limiter before Present) & 0x00992f30 (main-thread limiter):
 *    both hardcode `/ 60` (push 0x3c).
 *  - 0x0217b464/0x0217b468 double as the vsync interval: per-frame code at 0x00a50b1d copies them
 *    (via the config struct pointer at 0x02130090) into the present-interval globals, and the vtable
 *    getters 0x00a23f70/80 were only called by the calcFrameTime we replace.
 *  - 0x0217b468 (integer timestep): 122 references in .text:
 *      * 96 are 6-byte x87 memory ops (fild/fisub/fimul/fiadd) -> exact 6-byte swap to float!
 *      * 5 are 6-byte idiv [0x0217b468] velocity calculations -> SSE2 duration scaler!
 *      * ~15 are integer 60Hz tick accumulators (playtime clock, event timers, camera lerp)
 *        -> driven by a 60 Hz Bresenham fractional accumulator!
 *  - 0x006c58d0 / 0x006c5a30: GetConfigProfileInt / SetConfigProfileInt where param_id == 2
 *    is CONFIG_PROFILE_PARAMETER_ID_FRAMES_PER_SECOND (stubbed to 0 by Bandai Namco).
 */
#include "fps.h"
#include "autotest.h"
#include "glyphs.h"
#include "memory.h"
#include "options_menu.h"

#include <mmsystem.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* Rebased game globals */
static volatile uint32_t *g_timestep1       = NULL; /* 0x0217b464 */
static volatile uint32_t *g_timestep2       = NULL; /* 0x0217b468 */
static volatile float    *g_update_time1    = NULL; /* 0x021308b0 */
static volatile float    *g_update_time2    = NULL; /* 0x0213089c */
static volatile float    *g_scaled_ft       = NULL; /* 0x021308c0 */
static volatile float    *g_raw_ft          = NULL; /* 0x021308c4 */
static volatile float    *g_phys_ft         = NULL; /* 0x00d562d8 */
static volatile uint8_t  *g_in_cutscene     = NULL; /* 0x0213031c */
static CRITICAL_SECTION  *g_timescale_cs    = NULL; /* 0x0213e940 */
static volatile uintptr_t *g_timescale_end  = NULL; /* 0x0213e95c */
static volatile int64_t  *g_main_wait_qpc   = NULL; /* 0x02130948 */
static volatile uint32_t *g_movie_state     = NULL; /* 0x00ee886c: 0 none, 1 stopped, 2 playing, 3 paused */

/* Helper function inside main-thread limiter (0x00993260) */
typedef void (*PFN_Void)(void);
static PFN_Void g_main_limiter_precall = NULL;

/* Continuous float timestep (60 Hz ticks per frame: 2.0 @ 30fps, 1.0 @ 60fps, ~0.343 @ 175fps).
 * Accessed directly by patched x87 instructions and SSE2 idiv stub! */
float g_float_timestep = 2.0f;

/* Fractional 60 Hz integer accumulator (0 or 1 @ 175fps, 1 @ 60fps, 2 @ 30fps).
 * ONLY read by pure integer tick accumulators & camera lerp loops (never by idiv!).
 * Meanwhile the game's own timestep globals (0x0217b464/0x0217b468) ALWAYS stay >= 1
 * so unpatched callers like 0x00566c27 (idiv ecx) can never divide by zero! */
uint32_t g_bresenham_ticks = 2;

/* Camera smooth-follow always runs exactly one lerp iteration per frame (see the
 * hook_camera_follow scaling note). Kept as a redirectable DWORD so the two
 * camera-lerp loop bounds can read a constant 1 instead of the 0/1 Bresenham value. */
static uint32_t g_camera_lerp_ticks = 1;

/* The integer step the stock 30 FPS game runs with, for code that wants a fixed window of
 * "N stock frames" rather than a per-frame advance (0x0047dcd7). */
static uint32_t g_stock_step = 2;

/* This frame in stock frames (1/30 s): g_float_timestep / 2. For code that adds 1.0 per frame to a float. */
static float g_stock_frames = 1.0f;

static LARGE_INTEGER g_qpc_freq;
static int64_t       g_last_frame_qpc = 0;
static double        g_tick_accum     = 0.0;
static double        g_ticks60        = 2.0; /* this frame's 60 Hz ticks and seconds, before timeScale */
static double        g_frame_dt       = 1.0 / 30.0;
static double        g_game_clock     = 0.0; /* seconds of game time in all frames before this one */
static bool          g_timer_period_set = false;
static TzFrameCallback g_frame_cb = NULL;

/* The length of a typical recent frame in 60 Hz ticks: the median of the last frames, so that one long
 * frame does not show. For scripts that read the frame length once and then count with it. */
#define TYPICAL_FRAMES 31
static float g_recent_ticks[TYPICAL_FRAMES];
static int   g_recent_count = 0, g_recent_next = 0;

static void note_frame_ticks(double ticks60)
{
    g_recent_ticks[g_recent_next] = (float)ticks60;
    g_recent_next = (g_recent_next + 1) % TYPICAL_FRAMES;
    if (g_recent_count < TYPICAL_FRAMES)
        g_recent_count++;
}

static double typical_frame_ticks(void)
{
    float sorted[TYPICAL_FRAMES];
    int n = g_recent_count;
    if (n == 0)
        return g_ticks60;
    memcpy(sorted, g_recent_ticks, sizeof(sorted));
    for (int i = 1; i < n; i++)
    {
        float v = sorted[i];
        int j = i;
        for (; j > 0 && sorted[j - 1] > v; j--)
            sorted[j] = sorted[j - 1];
        sorted[j] = v;
    }
    return sorted[n / 2];
}
static uint32_t      g_frame_number = 0;

/* Trampolines for native Graphics Options Get/SetConfigProfileInt */
typedef int  (__cdecl *PFN_GetConfigProfileInt)(void *ctx, int param_id);
typedef void (__cdecl *PFN_SetConfigProfileInt)(void *ctx, int param_id, int reserved, int value);
static PFN_GetConfigProfileInt g_orig_get_cfg_int = NULL;
static PFN_SetConfigProfileInt g_orig_set_cfg_int = NULL;

/*
 * SSE2 replacement stub for the 5 `idiv dword [0x0217b468]` instructions.
 *
 * Input:  EAX = signed 32-bit duration in 60 Hz ticks (EDX sign-extended via cdq)
 * Output: EAX = round(duration / g_float_timestep), clamped away from 0 if input != 0
 *         EDX = 0
 * Preserves: ALL other GPRs (EBX, ECX, ESI, EDI, EBP, ESP), ALL x87 FPU registers,
 *            and XMM0 (saved/restored on stack).
 */
__attribute__((naked)) static void scale_duration_idiv_stub(void)
{
    __asm__ __volatile__(
        "test %%eax, %%eax\n\t"
        "jz 2f\n\t"
        "sub $8, %%esp\n\t"
        "movss %%xmm0, (%%esp)\n\t"
        "cvtsi2ss %%eax, %%xmm0\n\t"
        "divss %[ft], %%xmm0\n\t"
        "cvtss2si %%xmm0, %%eax\n\t"
        "test %%eax, %%eax\n\t"
        "jnz 1f\n\t"
        "mov $1, %%eax\n\t"
        "1:\n\t"
        "movss (%%esp), %%xmm0\n\t"
        "add $8, %%esp\n\t"
        "2:\n\t"
        "xor %%edx, %%edx\n\t"
        "ret\n\t"
        :
        : [ft] "m" (g_float_timestep)
    );
}

/* Flash movies played by the event UI (0x0057dbxx module) set their host frame rate once, when they
 * are created, to 60 / timestep. That sampled one arbitrary frame (a loading hitch could make the movie
 * run many times too fast). Give them a constant 60 Hz host and advance by real ticks instead. */
static const float g_movie_host_step = 1.0f;

/* Replaces `accum += movie_fps` (0x0079ebc0) with `accum += movie_fps * g_float_timestep`.
 * On entry ESI = movie state (accumulator at +0x54), [EBP-4] = movie_fps. Touches no registers. */
__attribute__((naked)) static void movie_accum_stub(void)
{
    __asm__ __volatile__(
        "flds -4(%%ebp)\n\t"
        "fmuls %[ft]\n\t"
        "fadds 0x54(%%esi)\n\t"
        "fstps 0x54(%%esi)\n\t"
        "ret\n\t"
        :
        : [ft] "m" (g_float_timestep)
    );
}

/*
 * The text scroller (update 0x0061cc50) turns its times from seconds into frames with 60 / timestep, read
 * in the one frame that sets it up, then moves by a fixed distance per frame. One long frame at that moment
 * (it has just read its text) made it scroll many times too fast, and so did the rate rising later on.
 * Its frames are now always the original 1/30 s ones, and each frame moves it by the time that passed.
 * Next to a movie it converts from 30 to the movie's rate itself, and a frame is one of the movie's.
 */
static const float g_scroll_step = 2.0f;
static const float g_scroll_frames_per_tick = 0.5f;

/* Replaces `fld [esi+0x34]; sub ecx, [esi+0x78]; fstp [ebp-8]` (0x0061fb43): the distance to move the text
 * this frame, now times g_float_timestep / 2. Changes ECX as the original does, and nothing else. */
__attribute__((naked)) static void scroll_distance_stub(void)
{
    __asm__ __volatile__(
        "flds 0x34(%%esi)\n\t"
        "fmuls %[ft]\n\t"
        "fmuls %[per_tick]\n\t"
        "subl 0x78(%%esi), %%ecx\n\t"
        "fstps -8(%%ebp)\n\t"
        "ret\n\t"
        :
        : [ft] "m" (g_float_timestep), [per_tick] "m" (g_scroll_frames_per_tick)
    );
}

bool fps_is_in_cutscene(void)
{
    if (!g_in_cutscene)
        return false;
    return ((*g_in_cutscene) & 0x01) != 0;
}

/* 0 = no limit */
static int get_active_target_fps(bool in_cutscene)
{
    if (in_cutscene && g_cfg.cutscene_fps > 0)
        return g_cfg.cutscene_fps;
    return config_gameplay_fps();
}

void fps_set_limit(int limit)
{
    g_cfg.fps_limit = limit;
    g_tick_accum = 0.0;
    g_recent_count = g_recent_next = 0; /* frames at the old rate say nothing about the new one */

    char name[32];
    fps_limit_name(limit, name, sizeof(name));
    tz_log("fps: limit -> %s", name);
}

void fps_limit_name(int limit, char *out, size_t size)
{
    if (limit == TZ_FPS_DISPLAY)
        snprintf(out, size, "Display (%d Hz)", config_display_hz());
    else if (limit == TZ_FPS_UNLIMITED)
        snprintf(out, size, "Unlimited");
    else
        snprintf(out, size, "%d FPS", limit);
}

void fps_cycle_limit(void)
{
    int choices[TZ_MAX_CHOICES];
    int n = options_menu_choices(OPT_FPS_LIMIT, choices), i = 0;
    while (i < n && choices[i] != g_cfg.fps_limit)
        i++;
    fps_set_limit(choices[(i + 1) % n]);
    options_menu_live_changed(OPT_FPS_LIMIT, true);
}

void fps_set_frame_callback(TzFrameCallback cb)
{
    g_frame_cb = cb;
}

/*
 * A pre-rendered movie sets the pace itself: while one plays, the game draws one frame per movie frame
 * (the render thread sits in BinkWait at 0x00622adb), whatever the limit. The movies are 24 FPS, but the
 * event running alongside, which shows the subtitles (0x005717a0), was timed against the original fixed
 * step of 2 ticks per frame: its clock is the movie's frame number times 2. In real time it gets 2.5 ticks
 * per movie frame and the subtitles run ahead of the speech, 20 seconds after 80. So a frame counts as
 * 2 ticks while a movie plays. A paused movie does not hold frames back; that is ordinary real time.
 */
#define MOVIE_PLAYING 2

static bool movie_sets_pace(void)
{
    return g_movie_state && *g_movie_state == MOVIE_PLAYING;
}

/* The movie state has no other users here, so make sure it is what we think: the game's own
 * "is a movie open" check (0x00621870) starts with mov ecx, [0x00ee886c]; xor al, al; cmp ecx, 2 */
static void find_movie_state(void)
{
    const uint8_t *check = (const uint8_t *)mem_rebase(0x00621870u);
    uint32_t state_va = (uint32_t)mem_rebase(0x00ee886cu);
    uint8_t expected[11] = { 0x8B, 0x0D, 0, 0, 0, 0, 0x32, 0xC0, 0x83, 0xF9, MOVIE_PLAYING };
    memcpy(expected + 2, &state_va, 4);
    if (memcmp(check, expected, sizeof(expected)) == 0)
    {
        g_movie_state = (volatile uint32_t *)(uintptr_t)state_va;
        tz_log("fps: movie subtitles follow the movie's frames (state at 0x00EE886C)");
    }
    else
    {
        tz_log("fps: WARNING - movie state check mismatch, subtitles in movies will run ahead");
    }
}

/* Live in-game timeScale (hitstop/pause/slow-mo): top of a stack protected by the game's CS */
static float read_time_scale(void)
{
    float time_scale = 1.0f;
    if (g_timescale_cs && g_timescale_end)
    {
        EnterCriticalSection(g_timescale_cs);
        uintptr_t end_ptr = *g_timescale_end;
        if (end_ptr > 0x10000u)
            time_scale = *(const float *)(end_ptr - 4);
        LeaveCriticalSection(g_timescale_cs);
    }
    return time_scale;
}

uint32_t fps_frame_number(void)
{
    return g_frame_number;
}

float fps_frame_ticks(void)
{
    return *g_update_time1;
}

uint32_t fps_logic_ticks(void)
{
    return g_bresenham_ticks;
}

/* Publish the current frame's duration to the game's float frame-time globals */
static void write_frame_time_globals(void)
{
    double time_scale = (double)read_time_scale();
    float upd = (float)(g_ticks60 * time_scale);
    *g_update_time1 = upd;
    *g_update_time2 = upd;
    *g_raw_ft       = (float)g_frame_dt;
    *g_scaled_ft    = (float)(g_frame_dt * time_scale);
    *g_phys_ft      = (float)g_frame_dt;
}

/* Shortest frame the game is told about; also keeps Unlimited from dividing by almost nothing */
#define MIN_FRAME_TIME (1.0 / 2000.0)

/*
 * Replacement for calcFrameTime (0x0094e720).
 * Preserves the game's live timeScale stack (hitstop/pause/slow-mo),
 * clamps delta against first-frame / Alt-Tab spikes, and drives both
 * float and Bresenham 60 Hz integer timestep values.
 */
static void __cdecl hook_calc_frame_time(void)
{
    /* The event stage set-up (0x00565ccf) calls this a second time inside a frame, only to pick up
     * a changed timeScale. Measuring there would cut the frame's delta to almost nothing. */
    if ((uintptr_t)__builtin_return_address(0) == mem_rebase(0x00565cd4u))
    {
        write_frame_time_globals();
        return;
    }

    g_game_clock += *g_scaled_ft;
    g_frame_number++;
    if (g_frame_cb)
        g_frame_cb();

    LARGE_INTEGER now_li;
    QueryPerformanceCounter(&now_li);
    int64_t now = now_li.QuadPart;

    bool in_cutscene = fps_is_in_cutscene();
    double freq = (double)g_qpc_freq.QuadPart;
    double dt_sec = (g_last_frame_qpc == 0) ? 1.0 / 60.0
                                           : (double)(now - g_last_frame_qpc) / freq;
    g_last_frame_qpc = now;

    /* Clamp delta to prevent div-by-zero or Alt-Tab/loading physics explosions.
     * Time added to a very short frame is taken off the next one, so jitter cannot speed the game up. */
    if (dt_sec < MIN_FRAME_TIME)
    {
        double added = MIN_FRAME_TIME - dt_sec;
        if (added < 0.010)
            g_last_frame_qpc += (int64_t)(added * freq);
        dt_sec = MIN_FRAME_TIME;
    }
    if (dt_sec > (1.0 / 15.0))
        dt_sec = 1.0 / 15.0;

    double ticks60;
    uint32_t safe_int_step; /* Always >= 1 for game's 0x0217b464 / 0x0217b468 */
    uint32_t accum_ticks;   /* Exact 60 Hz Bresenham ticks (may be 0 at >60 FPS) */

    bool stock_30 = (in_cutscene && g_cfg.cutscene_fps > 0) ? (g_cfg.cutscene_fps == 30)
                                                            : (g_cfg.fps_limit == 30);
    if (stock_30 || movie_sets_pace())
    {
        /* Faithful stock 30 FPS mode, and the step the events behind movies were timed with */
        ticks60       = 2.0;
        dt_sec        = 1.0 / 30.0;
        safe_int_step = 2;
        accum_ticks   = 2;
        g_tick_accum  = 0.0;
    }
    else
    {
        /* Any other rate: everything follows real elapsed time, so drops never slow the game */
        ticks60 = dt_sec * 60.0;
        safe_int_step = 1;

        if (g_cfg.fix_high_fps_logic)
        {
            g_tick_accum += ticks60;
            accum_ticks = (uint32_t)g_tick_accum;
            if (accum_ticks > 4) accum_ticks = 4;
            g_tick_accum -= (double)accum_ticks;
        }
        else
        {
            accum_ticks = 1;
        }
    }

    g_float_timestep  = (float)ticks60;
    g_stock_frames    = (float)(ticks60 * 0.5);
    g_bresenham_ticks = accum_ticks;

    *g_timestep1 = safe_int_step;
    *g_timestep2 = safe_int_step;

    g_ticks60  = ticks60;
    g_frame_dt = dt_sec;
    note_frame_ticks(ticks60);
    write_frame_time_globals();
    autotest_on_frame_time();
}

/*
 * Replacement for render-thread software limiter (0x00990f40), called right before Present().
 * Paces against an absolute deadline: a frame that comes out late shortens the next wait, so the
 * average rate is the cap itself. Sleep(1) for the bulk of the wait, then a spin for the last ~1.8 ms.
 */
static void __cdecl hook_render_frame_limiter(void)
{
    static int64_t s_deadline = 0;
    static int64_t s_period   = 0;

    int target_fps = get_active_target_fps(fps_is_in_cutscene());
    if (target_fps <= 0)
        return;

    int64_t period      = g_qpc_freq.QuadPart / target_fps;
    int64_t spin_margin = (g_qpc_freq.QuadPart * 18) / 10000; /* 1.8 ms */

    LARGE_INTEGER now_li;
    QueryPerformanceCounter(&now_li);

    /* First frame, new cap, or more than a frame behind: start again from here instead of
     * rushing out a burst of frames to catch up */
    if (period != s_period || now_li.QuadPart - s_deadline > period)
    {
        s_period   = period;
        s_deadline = now_li.QuadPart;
    }

    while (now_li.QuadPart < s_deadline)
    {
        if (s_deadline - now_li.QuadPart > spin_margin)
            Sleep(1);
        else
            SwitchToThread();
        QueryPerformanceCounter(&now_li);
    }
    s_deadline += period;
}

/*
 * Replacement for main-thread software limiter (0x00992f30).
 * Keeps internal pre-call (0x00993260) and updates timestamp [0x02130948],
 * returning 1 immediately so the render-thread limiter is the single pacer.
 */
static uint8_t __cdecl hook_main_frame_limiter(void)
{
    if (g_main_limiter_precall)
        g_main_limiter_precall();

    LARGE_INTEGER now_li;
    QueryPerformanceCounter(&now_li);
    if (g_main_wait_qpc)
        *g_main_wait_qpc = now_li.QuadPart;

    return 1;
}

/* Config profile hooks: our own parameters are answered here, the rest goes to the game */
#define PARAM_ID_PS_PAD 0x545A01 /* not a game id: our Lua code asks whether a PlayStation pad is in use */
#define PARAM_ID_CLOCK  0x545A02 /* also ours: game time up to the start of this frame, in us, 30 bits */
#define PARAM_ID_TYPICAL_TICKS 0x545A03 /* also ours: a typical recent frame in ticks x timeScale, x 65536 */
#define TZ_STR2(x) #x
#define TZ_STR(x) TZ_STR2(x)

static int __cdecl hook_get_config_profile_int(void *ctx, int param_id)
{
    if (param_id == PARAM_ID_PS_PAD)
        return glyphs_playstation_wanted() ? 1 : 0;
    if (param_id == PARAM_ID_CLOCK)
        return (int)((uint64_t)(g_game_clock * 1e6) & 0x3FFFFFFFu);
    if (param_id == PARAM_ID_TYPICAL_TICKS)
        return (int)(typical_frame_ticks() * (double)read_time_scale() * 65536.0);
    int value;
    if (options_menu_get(param_id, &value))
        return value;
    return g_orig_get_cfg_int(ctx, param_id);
}

static void __cdecl hook_set_config_profile_int(void *ctx, int param_id, int reserved, int value)
{
    if (options_menu_set(param_id, value))
        return;
    g_orig_set_cfg_int(ctx, param_id, reserved, value);
}

/*
 * Lua f_parser hook (0x00874720): the game's scripts arrive here as compiled chunks. A few are replaced by
 * source that loads the original chunk with loadstring(...) and then changes what it defined.
 */
typedef struct {
    size_t      n;
    const char *p;
    void       *reader;
    void       *data;
    void       *L;
} TZ_LuaZIO;

typedef struct {
    const char *s;
    size_t      size;
} TZ_LuaLoadS;

typedef struct {
    TZ_LuaZIO  *z;
    void       *buff_buf;
    size_t      buff_n;
    size_t      buff_sz;
    const char *name;
} TZ_LuaSParser;

typedef void (__cdecl *PFN_LuaFParser)(void *L, TZ_LuaSParser *p);
static PFN_LuaFParser g_orig_lua_fparser = NULL;
static char          *g_wrapped_lua      = NULL;
static size_t         g_wrapped_len      = 0;

/* Build Lua source that runs `head`, loads the original compiled chunk as _tz_orig, then runs `tail` */
static bool build_wrapped_lua(const uint8_t *orig_luac, size_t orig_len, const char *head, const char *tail)
{
    static const char load_open[]  = "local _tz_orig = assert(loadstring(\"";
    static const char load_close[] = "\"))\n";
    size_t head_len = strlen(head), tail_len = strlen(tail);

    size_t total = head_len + sizeof(load_open) + orig_len * 4 + sizeof(load_close) + tail_len + 1;
    char *buf = (char *)HeapAlloc(GetProcessHeap(), 0, total);
    if (!buf)
        return false;

    char *w = buf;
    memcpy(w, head, head_len);
    w += head_len;
    memcpy(w, load_open, sizeof(load_open) - 1);
    w += sizeof(load_open) - 1;

    for (size_t i = 0; i < orig_len; i++)
    {
        unsigned v = orig_luac[i];
        w[0] = '\\';
        w[1] = (char)('0' + (v / 100));
        w[2] = (char)('0' + ((v / 10) % 10));
        w[3] = (char)('0' + (v % 10));
        w += 4;
    }

    memcpy(w, load_close, sizeof(load_close) - 1);
    w += sizeof(load_close) - 1;
    memcpy(w, tail, tail_len);
    w += tail_len;
    *w = '\0';

    if (g_wrapped_lua)
        HeapFree(GetProcessHeap(), 0, g_wrapped_lua);
    g_wrapped_lua = buf;
    g_wrapped_len = (size_t)(w - buf);
    return true;
}

/*
 * Event scripts that count frames.
 *
 * Field events are Lua coroutines resumed once per frame, and these shared helpers wait or animate by
 * counting coroutine.yield() calls, assuming the stock 30 FPS (one yield = 2 ticks). At 175 FPS a
 * 1.5 s TO12Utility.WaitFrame(45) lasted 0.26 s, and scripted turns, fades and camera moves ran as
 * many times too fast.
 *
 * The listed functions get an environment whose coroutine.yield() returns once 2 ticks (1/30 s) of real
 * time have passed, carrying the remainder over per coroutine. At 30 FPS that is exactly one yield.
 * Only functions that do nothing but count or step by frames are listed. Left alone: anything that
 * polls button presses (a press lasts one frame, so it could be missed: TO12Discovery.Find,
 * TO12BattleEvent.ViewSystemBook), anything that has to ask for something every frame (the VisitCommon
 * of save and warp points keeps their prompt up). The Move_Pos_* walkers need more than this: see
 * g_walker_scripts.
 */
typedef struct {
    const char *chunk;  /* Lua chunk name; also the global table its functions live in */
    const char *funcs;  /* Lua list of function names, or NULL for the whole chunk */
} FrameCountingScript;

static const FrameCountingScript g_frame_scripts[] = {
    { "TO12Utility",           "'WaitFrame'" },
    { "MenuFunction",          "'Sleep'" },
    { "TO12_PlayerCamControl", NULL },
    { "TO12_PlayerControl",    "'Lookat_Vec','Lookat','Turn_Dir','Turn_Dir_Base3','Turn_Dir_Base2',"
                               "'Object_Fade','WaitAnimationEnd'" },
    { "TO12_NpcControl",       "'Turn_Dir_Nlmn'" },
    /* Waits and fades counted in frames, outside the events */
    { "TO12CameraQuake",       "'SetCameraQuake'" },   /* the quake's own ramp: see the 0x00636AE6 patch */
    { "TO12SavePoint",         "'VisitFirst','VisitSealed','VisitRelease'" },
    { "TO12WarpPoint",         "'VisitFirst','VisitSealed','VisitRelease'" },
    { "TO12Shop",              "'OnExecInnEvent','InnPlayJingle'" },
    { "TO12_MAP_VVA_STAND_FIRE",         "'FireIn','FireOut'" },
    { "TO12_MAP_IGR_FIRE_DOOR",          "'Demo_Fire_Water'" },
    { "TO12_GIMWALL_COMMON",             "'Break'" },
    { "TO12_PlayerActionBreakSpiderWeb", "'Break'" },
    { "TO12_MGS_D00_MIN_BTL_EVENT",      "'Object_Fade'" },
};

static const char g_gate_head[] =
    "if not rawget(_G, '_tz_env') then\n"
    "  local raw, run = coroutine.yield, coroutine.running\n"
    "  local acc = setmetatable({}, { __mode = 'k' })\n"
    "  local paced = setmetatable({}, { __mode = 'k' })\n"
    "  rawset(_G, '_tz_paced', paced)\n"
    "  local function gate(...)\n"
    "    local c = run()\n"
    "    if c and paced[c] then return raw(...) end\n"
    "    local a = c and acc[c] or 0\n"
    "    repeat\n"
    "      raw(...)\n"
    "      a = a + TO12.GetFrameRealTime() * 60\n"
    "    until a > 1.98\n"
    "    a = a - 2\n"
    "    if a > 2 then a = 2 end\n"
    "    if c then acc[c] = a end\n"
    "  end\n"
    "  rawset(_G, '_tz_env', setmetatable(\n"
    "    { coroutine = setmetatable({ yield = gate }, { __index = coroutine }) },\n"
    "    { __index = _G, __newindex = _G }))\n"
    "end\n";

/*
 * Gimmick scripts that turn the frame rate into a number for something else.
 *
 * The dungeon gimmicks share GimmickFunction, which knows about frame rates: GetFps() is 60 / ticks in this
 * frame and ConvertFrame(f) is f * GetFps() / 60, the number of frames that f ticks take. That is right
 * where it is used to count frames. A few callers pass the result on as if it were still the stock game's
 * 30, and with the real frame rate their numbers grow with it:
 *  - FadeoutBlack / FadeoutWhite give ConvertFrame(f) to TO12.Fade.Out, which takes ticks: a fade-out
 *    lasts fps/30 times too long (60 ticks: 0.5 s in the stock game, 2.9 s at 175 FPS).
 *  - The fire shrine's lift starts its arrival SPEED * ConvertFrame(180) from the floor and then moves for
 *    at most 180 ticks: 450 units in the stock game, about 2,600 at 175 FPS, of which it covers 900 and
 *    stops, leaving the player in the shaft.
 *  - Pendrago's turn-back fades and waits for GetFps() ticks (17 s for 1.8 s), and the falls in Cambria
 *    Caverns use (ticks / GetFps())^2 for the height, which shrinks to 3% at 175 FPS.
 * The listed functions get an environment in which GimmickFunction answers these calls with the stock
 * game's numbers: ConvertFrame(f) = f / 2, and for the second kind GetFps() = 30 as well. Everything else
 * they ask GimmickFunction, such as Get1Frame() for their loops, is the real thing.
 */
typedef struct {
    const char *chunk;   /* Lua chunk name; also the global table its functions live in */
    const char *funcs;   /* Lua list of function names */
    const char *env;     /* "half": ConvertFrame(f) = f / 2; "fps30": GetFps() = 30 as well;
                            "steady": the frame length it reads is a typical recent frame's */
} StockRateScript;

static const StockRateScript g_stock_rate_scripts[] = {
    { "GimmickFunction",          "'FadeoutBlack','FadeoutWhite'",             "half" },
    { "TO12_MAP_IGR_LIFT",        "'Task_MovePlayer_Out','Task_MoveObject_Out'", "half" },
    { "TO12_MAP_TOW_PDC_GIMMICK", "'StayBack'",                                "fps30" },
    { "MAP_DUN07_CBR_GIMROCK",    "'AnimationTouchDown','AnimationCrack'",     "fps30" },
    { "MAP_DUN07_CBR_EVEFLOOR",   "'AnimationTouchDown','AnimationCrack'",     "fps30" },
    { "TO12_MGS_D00_MIN_BTL_EVENT", "'Escape_Minotauros'",                     "fps30" }, /* a fade of 600 / GetFps() frames */
    /* GimmickFunction's own idea of the frame: its callers read it once and then loop with it, so one
     * long frame at that moment made a whole move run up to 12 times too fast */
    { "GimmickFunction",          "'Get1Frame','GetFps'",                      "steady" },
    /* The simplest scripted walk works out its step per frame once, from the first frame's length */
    { "TO12_PlayerControl",       "'Move_Pos_Base'",                           "steady" },
};

static const char g_rate_head[] =
    "if not rawget(_G, '_tz_rate') then\n"
    "  local function stand_in(name, over)\n"
    "    return setmetatable(over, { __index = function(_, k) return _G[name][k] end })\n"
    "  end\n"
    "  local function env(t) return setmetatable(t, { __index = _G, __newindex = _G }) end\n"
    "  local function half(_, f) return f / 2 end\n"
    "  local function typical() return TO12.GetConfigProfileInt(0, " TZ_STR(PARAM_ID_TYPICAL_TICKS) ", 0) / 65536 end\n"
    "  rawset(_G, '_tz_rate', {\n"
    "    half = env({ GimmickFunction = stand_in('GimmickFunction', { ConvertFrame = half }) }),\n"
    "    fps30 = env({ GimmickFunction = stand_in('GimmickFunction',\n"
    "                  { ConvertFrame = half, GetFps = function() return 30 end }) }),\n"
    "    steady = env({ TO12 = stand_in('TO12', { GetUpdateTime = typical,\n"
    "                  GetFrameTime = function() return typical() / 60 end }) }) })\n"
    "end\n";

/*
 * Scripted walks in events (Move_Pos_Stop, Move_Pos_SmoothDelay and the NPC and party versions all end up in
 * the functions listed here; 180 of the 498 event scripts use one).
 *
 * A walker is a loop that runs once per frame: it turns the character a step, hands the character
 * controller a velocity with Walk(v), and yields. Three things in it depend on the frame rate:
 *  - It brakes by 5% per pass, so the slow-down from a run took 0.16 s and 40 units at 175 FPS instead of
 *    1 s and 250 units, and the character walked the rest: a second late over 600 units.
 *  - Its walking speed is worked out with the first frame's length and later divided by the current
 *    frame's. A long first frame (events start on one) sent the character to its mark at up to 4,800
 *    units a second, seven times a run.
 *  - Every fourth pass it gives up if the character has hardly moved. Four passes are 4/30 s in the stock
 *    game but 17 ms at 240 FPS, less than one of our fixed 1/60 s collision steps: walks ended where they
 *    began (3 in 20 at 200 FPS, 5 in 12 unlimited, and after any long frame).
 * So a walker gets what the stock game gave it: its loop runs once per 1/30 s, TO12.GetFrameTime() is
 * 1/30 inside it, and the turn coroutine it steps itself is not held back a second time. Walk(v) only
 * lasts for one controller step, so on the frames in between the last velocity is handed over again and
 * the character keeps moving every frame.
 */
static const FrameCountingScript g_walker_scripts[] = {
    { "TO12_PlayerControl",            "'Move_Pos_SmoothDelay_AddSpeed'" },
    { "TO12_NpcControl",               "'Move_Pos_SmoothDelay_NPC_SelectSpeed'" },
    { "SUB_001_100_070_010_PF_Script", "'Move_Pos_SmoothDelay_PF'" },   /* its own copy of the NPC walker */
};

static const char g_walk_head[] =
    "if not rawget(_G, '_tz_walk') then\n"
    "  local raw, run, create = coroutine.yield, coroutine.running, coroutine.create\n"
    "  local acc = setmetatable({}, { __mode = 'k' })\n"
    "  local last = setmetatable({}, { __mode = 'k' })\n"   /* coroutine -> { character, velocity } */
    "  local function gate(...)\n"
    "    local c = run()\n"
    "    local a = c and acc[c] or 0\n"
    "    while true do\n"
    "      raw(...)\n"
    "      a = a + TO12.GetFrameRealTime() * 60\n"
    "      if a > 1.98 then break end\n"
    "      local w = c and last[c]\n"
    "      if w then w[1]:Walk(w[2]) end\n"
    "    end\n"
    "    a = a - 2\n"
    "    if a > 2 then a = 2 end\n"
    "    if c then acc[c] = a last[c] = nil end\n"
    "  end\n"
    "  local function stand_in(real)\n"                     /* the character, noting each Walk(v) */
    "    return setmetatable({}, { __index = function(t, k)\n"
    "      local f = real[k]\n"
    "      local kind = type(f)\n"
    "      if kind ~= 'function' and kind ~= 'userdata' then return f end\n"
    "      local m\n"
    "      if k == 'Walk' then\n"
    "        m = function(_, v, ...)\n"
    "          local c = run()\n"
    "          if c and select('#', ...) == 0 then last[c] = { real, v } end\n"
    "          return f(real, v, ...)\n"
    "        end\n"
    "      else\n"
    "        m = function(_, ...) return f(real, ...) end\n"
    "      end\n"
    "      rawset(t, k, m)\n"
    "      return m\n"
    "    end })\n"
    "  end\n"
    "  local util = setmetatable({ Get_Obj2Component = function(obj, kind)\n"
    "    local c, n = TO12_EventUtillty.Get_Obj2Component(obj, kind)\n"
    "    if c and kind == 'CollisionCharacter' then c = stand_in(c) end\n"
    "    return c, n\n"
    "  end }, { __index = function(_, k) return TO12_EventUtillty[k] end })\n"
    "  rawset(_G, '_tz_walk', setmetatable({\n"
    "    coroutine = setmetatable({ yield = gate, create = function(f)\n"
    "      local co = create(f)\n"
    "      _tz_paced[co] = true\n"
    "      return co\n"
    "    end }, { __index = coroutine }),\n"
    "    TO12 = setmetatable({ GetFrameTime = function() return 1 / 30 end },\n"
    "                        { __index = function(_, k) return TO12[k] end }),\n"
    "    TO12_EventUtillty = util }, { __index = _G, __newindex = _G }))\n"
    "end\n";

static bool append_setfenv(char *tail, size_t size, size_t *used, const char *funcs, const char *chunk, const char *env)
{
    int n = snprintf(tail + *used, size - *used,
                     "for _, n in ipairs({ %s }) do\n"
                     "  local f = %s[n]\n"
                     "  if type(f) == 'function' then setfenv(f, %s) end\n"
                     "end\n",
                     funcs, chunk, env);
    if (n <= 0 || (size_t)n >= size - *used)
        return false;
    *used += (size_t)n;
    return true;
}

static bool append_rate_setfenv(char *tail, size_t size, size_t *used, const StockRateScript *rs)
{
    char env[32];
    snprintf(env, sizeof(env), "_tz_rate.%s", rs->env);
    return append_setfenv(tail, size, used, rs->funcs, rs->chunk, env);
}

/* Wraps a chunk that has rows in g_frame_scripts, g_stock_rate_scripts or g_walker_scripts; false if none */
static bool build_wrapped_script_envs(const char *chunk, const uint8_t *orig_luac, size_t orig_len)
{
    static char head[sizeof(g_gate_head) + sizeof(g_rate_head) + sizeof(g_walk_head)];
    char tail[2048];
    size_t used = 0;
    bool any = false, whole = false;

    for (size_t k = 0; k < sizeof(g_frame_scripts) / sizeof(g_frame_scripts[0]); k++)
    {
        if (strcmp(chunk, g_frame_scripts[k].chunk) != 0)
            continue;
        any = true;
        if (!g_frame_scripts[k].funcs)
            whole = true;
    }
    for (size_t k = 0; k < sizeof(g_stock_rate_scripts) / sizeof(g_stock_rate_scripts[0]); k++)
        if (strcmp(chunk, g_stock_rate_scripts[k].chunk) == 0)
            any = true;
    for (size_t k = 0; k < sizeof(g_walker_scripts) / sizeof(g_walker_scripts[0]); k++)
        if (strcmp(chunk, g_walker_scripts[k].chunk) == 0)
            any = true;
    if (!any)
        return false;

    int n = snprintf(tail, sizeof(tail), "%s", whole ? "setfenv(_tz_orig, _tz_env)\n_tz_orig()\n" : "_tz_orig()\n");
    used = (size_t)n;
    for (size_t k = 0; k < sizeof(g_frame_scripts) / sizeof(g_frame_scripts[0]); k++)
    {
        const FrameCountingScript *fs = &g_frame_scripts[k];
        if (strcmp(chunk, fs->chunk) == 0 && fs->funcs &&
            !append_setfenv(tail, sizeof(tail), &used, fs->funcs, fs->chunk, "_tz_env"))
            return false;
    }
    for (size_t k = 0; k < sizeof(g_stock_rate_scripts) / sizeof(g_stock_rate_scripts[0]); k++)
    {
        const StockRateScript *rs = &g_stock_rate_scripts[k];
        if (strcmp(chunk, rs->chunk) == 0 &&
            !append_rate_setfenv(tail, sizeof(tail), &used, rs))
            return false;
    }

    for (size_t k = 0; k < sizeof(g_walker_scripts) / sizeof(g_walker_scripts[0]); k++)
    {
        const FrameCountingScript *ws = &g_walker_scripts[k];
        if (strcmp(chunk, ws->chunk) == 0 &&
            !append_setfenv(tail, sizeof(tail), &used, ws->funcs, ws->chunk, "_tz_walk"))
            return false;
    }

    snprintf(head, sizeof(head), "%s%s%s", g_gate_head, g_rate_head, g_walk_head);
    return build_wrapped_lua(orig_luac, orig_len, head, tail);
}

/*
 * The walk/run animation in the field (NTS_MTR_DEFAULT_FIELD_PASS.OnUpdate) is blended by the character's
 * speed: the distance it moved since the last update over TO12.GetFrameTime(). That distance was covered
 * during the previous frame, so with frames of uneven length the speed was wrong, up to the point of
 * showing the fast run's pose for a few frames after every long frame. It is then averaged over 3 updates,
 * 0.1 s in the original game but nothing at 175 FPS.
 *
 * Here the distance is divided by the time that really passed, and the average covers 0.1 s: ours comes
 * before the script's own, which adds two frames. At 30 FPS both are what the game did.
 */
static bool build_wrapped_field_motion(const uint8_t *orig_luac, size_t orig_len)
{
    char tail[2560];
    int n = snprintf(tail, sizeof(tail),
        "_tz_orig()\n"
        "local m = NTS_MTR_DEFAULT_FIELD_PASS\n"
        "if m and m.OnUpdate then\n"
        "  local update, now = m.OnUpdate, nil\n"
        "  local function average(s, speed)\n"
        "    local v, d, time = s.speeds, s.times, s.time\n"
        "    table.insert(v, 1, speed)\n"
        "    table.insert(d, 1, time)\n"
        "    local window = math.max(0.099 - 2 * time, time / 2)\n"
        "    local left, sum, i = window, 0, 1\n"
        "    while v[i] and left > 0 do\n"
        "      local t = math.min(d[i], left)\n"
        "      sum, left, i = sum + v[i] * t, left - t, i + 1\n"
        "    end\n"
        "    while v[i] do\n"
        "      table.remove(v)\n"
        "      table.remove(d)\n"
        "    end\n"
        "    return sum / (window - left)\n"
        "  end\n"
        "  local to12 = { GetFrameTime = function() return now.time end }\n"
        "  local tl = { Max = function(speed, slowest)\n" /* its one use is on the speed */
        "    now.slowest = slowest\n"
        "    now.moved = true\n"
        "    return average(now, TL.Max(speed, slowest))\n"
        "  end }\n"
        "  setmetatable(to12, { __index = function(_, k) return TO12[k] end })\n"
        "  setmetatable(tl, { __index = function(_, k) return TL[k] end })\n"
        "  setfenv(update, setmetatable({ TO12 = to12, TL = tl }, { __index = _G, __newindex = _G }))\n"
        "  m.OnUpdate = function(self, ...)\n"
        "    local s = self.mTzMotion\n"
        "    if not s then\n"
        "      s = { speeds = {}, times = {}, slowest = 200 }\n"
        "      self.mTzMotion = s\n"
        "    end\n"
        "    local clock = TO12.GetConfigProfileInt(0, %d, 0)\n"
        "    local time = s.clock and (clock - s.clock) %% 1073741824 / 1000000 or 0\n"
        "    s.clock = clock\n"
        "    s.time = time > 0 and time or math.max(TO12.GetFrameTime(), 0.0005)\n"
        "    s.moved = false\n"
        "    now = s\n"
        "    update(self, ...)\n"
        "    if not s.moved and average(s, s.slowest) > s.slowest * 1.01 then\n"
        "      local h = self.mVelocityRateHistory\n" /* stopped for less than 0.1 s: the average has it */
        "      if h and h[2] then h[1] = h[2] end\n"
        "    end\n"
        "  end\n"
        "end\n", PARAM_ID_CLOCK);
    if (n <= 0 || (size_t)n >= sizeof(tail))
        return false;

    return build_wrapped_lua(orig_luac, orig_len, "", tail);
}

/*
 * Controls Settings names the pad with STR_MENU_KEYCONFIG_KEY_CONTROLLER_SET_X360 ("Xbox 360 Controller")
 * whatever it is. GetControllerList() returns { keyboard, XInput pads..., DirectInput pads... } and is
 * called for every redraw of the "Input" row, so the name is substituted there, only for the pad on our
 * slot, and the row is redrawn when the player switches pads with the screen open.
 */
static bool build_wrapped_key_config_lua(const uint8_t *orig_luac, size_t orig_len)
{
    char tail[1536];
    int n = snprintf(tail, sizeof(tail),
        "_tz_orig()\n"
        "local m = MenuKeyPCMain\n"
        "if m and m.GetControllerList and m.OnUpdate then\n"
        "  local function ps() return TO12.GetConfigProfileInt(0, %d, 0) == 1 end\n"
        "  local list, update, shown = m.GetControllerList, m.OnUpdate, nil\n"
        "  m.GetControllerList = function(self)\n"
        "    local t = list(self)\n"
        "    if ps() then\n"
        "      local i = math.min(%d, TO12.GetXPadNum() + 1)\n"
        "      if i > 1 and t[i] then t[i] = string.gsub(t[i], 'Xbox 360', 'DualSense') end\n"
        "    end\n"
        "    return t\n"
        "  end\n"
        "  m.OnUpdate = function(self)\n"
        "    local r = update(self)\n"
        "    local now = ps()\n"
        "    if shown ~= nil and shown ~= now and self.mList and self.mList.mListItem[2] then\n"
        "      self.mList.mListItem[2]:DrawMe()\n"
        "    end\n"
        "    shown = now\n"
        "    return r\n"
        "  end\n"
        "end\n", PARAM_ID_PS_PAD, g_cfg.dualsense_slot + 2);
    if (n <= 0 || (size_t)n >= sizeof(tail))
        return false;

    return build_wrapped_lua(orig_luac, orig_len, "", tail);
}

static void __cdecl hook_lua_fparser(void *L, TZ_LuaSParser *p)
{
    autotest_note_lua_state(L);
    if (p && p->z && p->z->reader == (void *)mem_rebase(0x0085fe00u) && p->z->data && p->name)
    {
        TZ_LuaLoadS *ls = (TZ_LuaLoadS *)p->z->data;
        if (ls->s && ls->size > 16 && ls->s[0] == 0x1B)
        {
            const uint8_t *luac = (const uint8_t *)ls->s;
            bool wrapped = false;

            static char menu_script[8192];
            if (options_menu_script(p->name, menu_script, sizeof(menu_script)))
            {
                wrapped = build_wrapped_lua(luac, ls->size, "", menu_script);
                if (wrapped)
                    tz_log("options: changed menu script %s", p->name);
            }
            else if (strcmp(p->name, "MenuKeyPCMain") == 0)
            {
                wrapped = build_wrapped_key_config_lua(luac, ls->size);
                if (wrapped)
                    tz_log("fps: Controls Settings names the pad in use");
            }
            else if (g_cfg.fix_high_fps_logic && strcmp(p->name, "NTS_MTR_DEFAULT_FIELD_PASS") == 0)
            {
                wrapped = build_wrapped_field_motion(luac, ls->size);
                if (wrapped)
                    tz_log("fps: walk/run animation follows the real speed");
            }
            else if (g_cfg.fix_high_fps_logic)
            {
                wrapped = build_wrapped_script_envs(p->name, luac, ls->size);
                if (wrapped)
                    tz_log("fps: script %s counts in the stock game's frames", p->name);
            }

            if (wrapped)
            {
                ls->s    = g_wrapped_lua;
                ls->size = g_wrapped_len;
                p->z->n  = 0;
                p->z->p  = NULL;
            }
        }
    }
    g_orig_lua_fparser(L, p);
}

/*
 * Camera smooth-follow (0x00634EF0): `void (obj*, float factor, uint8_t snap)`.
 *
 * The body loops `[0x0217b468]` times doing `pos += (target - pos) * factor`.
 * At 30 FPS that is 2 iterations, 1 at 60 FPS. At >60 FPS the Bresenham
 * accumulator made it alternate 0/1 iterations, so the camera froze every other
 * frame and visibly stuttered the player position (the "blurred back-and-forth").
 *
 * Fix: force the loop to a single iteration (via g_camera_lerp_ticks == 1) and
 * pre-scale `factor` to the exact equivalent of the fractional iteration count:
 *     scaled = 1 - (1 - factor) ^ g_float_timestep
 * which is exact at 30/60 FPS and smooth at high refresh.
 */
typedef void (__cdecl *PFN_CameraFollow)(void *obj, float factor, uint8_t snap);
static PFN_CameraFollow g_orig_camera_follow = NULL;

static void __cdecl hook_camera_follow(void *obj, float factor, uint8_t snap)
{
    float ft = g_float_timestep;
    if (ft < 0.05f) ft = 0.05f;
    if (ft > 4.0f)  ft = 4.0f;

    float base = 1.0f - factor;
    if (base < 0.0f) base = 0.0f;
    if (base > 1.0f) base = 1.0f;

    float scaled = 1.0f - powf(base, ft);
    if (scaled < 0.0f) scaled = 0.0f;
    if (scaled > 1.0f) scaled = 1.0f;

    g_orig_camera_follow(obj, scaled, snap);
}

/*
 * Converts all 6-byte x87 integer-timestep memory ops referencing 0x0217b468
 * into exact 6-byte float memory ops referencing &g_float_timestep,
 * and hooks all 5 `idiv dword [0x0217b468]` sites to our SSE2 duration scaler.
 */
static void patch_high_fps_timestep_sites(uintptr_t timestep2_addr)
{
    uintptr_t text_start = mem_rebase(0x00401000u);
    size_t    text_size  = 0x008b0a05u;
    uint8_t  *code       = (uint8_t *)text_start;

    uint32_t target_u32  = (uint32_t)timestep2_addr;
    uint32_t float_u32   = (uint32_t)(uintptr_t)&g_float_timestep;

    int count_fild = 0, count_fisub = 0, count_fimul = 0, count_fiadd = 0, count_idiv = 0;

    for (size_t i = 2; i + 4 <= text_size; i++)
    {
        uint32_t imm;
        memcpy(&imm, code + i, 4);
        if (imm != target_u32)
            continue;

        uint8_t op0 = code[i - 2];
        uint8_t op1 = code[i - 1];
        uint8_t new_ins[6];

        if (op0 == 0xDB && op1 == 0x05)
        {
            /* fild dword [timestep2] -> fld dword [&g_float_timestep] */
            new_ins[0] = 0xD9; new_ins[1] = 0x05;
            memcpy(new_ins + 2, &float_u32, 4);
            if (mem_write(code + i - 2, new_ins, 6, true))
                count_fild++;
        }
        else if (op0 == 0xDA && op1 == 0x25)
        {
            /* fisub dword [timestep2] -> fsub dword [&g_float_timestep] */
            new_ins[0] = 0xD8; new_ins[1] = 0x25;
            memcpy(new_ins + 2, &float_u32, 4);
            if (mem_write(code + i - 2, new_ins, 6, true))
                count_fisub++;
        }
        else if (op0 == 0xDA && op1 == 0x0D)
        {
            /* fimul dword [timestep2] -> fmul dword [&g_float_timestep] */
            new_ins[0] = 0xD8; new_ins[1] = 0x0D;
            memcpy(new_ins + 2, &float_u32, 4);
            if (mem_write(code + i - 2, new_ins, 6, true))
                count_fimul++;
        }
        else if (op0 == 0xDA && op1 == 0x05)
        {
            /* fiadd dword [timestep2] -> fadd dword [&g_float_timestep] */
            new_ins[0] = 0xD8; new_ins[1] = 0x05;
            memcpy(new_ins + 2, &float_u32, 4);
            if (mem_write(code + i - 2, new_ins, 6, true))
                count_fiadd++;
        }
        else if (op0 == 0xF7 && op1 == 0x3D)
        {
            /* idiv dword [timestep2] -> call scale_duration_idiv_stub; nop */
            if (mem_install_call(code + i - 2, (void *)(uintptr_t)scale_duration_idiv_stub, 6))
                count_idiv++;
        }
    }

    /* Redirect ONLY the verified pure integer tick-accumulator & camera-lerp sites
     * to read &g_bresenham_ticks (exact 60 Hz average, never touches idiv sites like 0x00566bb0!). */
    static const uint32_t accum_operand_vas[] = {
        0x0077c831u, /* playtime clock 64-bit += ticks */
        0x0079b094u, /* task elapsed ticks += ticks */
        0x00563ce2u, /* event stage Wait ChangeMap += ticks */
        0x00582323u, /* timer += ticks */
        0x005396aau, /* timer += ticks */
        0x005193a8u, /* timer64 += ticks */
        0x0051977au, /* add eax, [ticks] */
        0x005197f2u, /* add eax, [ticks] */
        0x005080c2u, /* timer += ticks */
        0x0045e927u, /* timer += ticks */
        0x004a6e24u, /* battle gauge recovery (0x004a0d20): gauge += rate * ticks, elapsed += ticks */
        0x0047dcd8u, /* battle hit check: ignore hits in the last 2 stock frames of an animation */
        0x00634f35u, /* camera lerp loop cmp [ticks], edi */
        0x00635168u, /* camera lerp loop cmp edi, [ticks] */
    };
    uint32_t accum_u32 = (uint32_t)(uintptr_t)&g_bresenham_ticks;
    uint32_t lerp_u32  = (uint32_t)(uintptr_t)&g_camera_lerp_ticks;
    uint32_t stock_u32 = (uint32_t)(uintptr_t)&g_stock_step;
    int count_accum = 0;
    for (size_t k = 0; k < sizeof(accum_operand_vas) / sizeof(accum_operand_vas[0]); k++)
    {
        bool is_camera = (accum_operand_vas[k] == 0x00634f35u ||
                          accum_operand_vas[k] == 0x00635168u);
        bool is_window = (accum_operand_vas[k] == 0x0047dcd8u);
        uint8_t *op_ptr = (uint8_t *)mem_rebase(accum_operand_vas[k]);
        uint32_t cur_imm = 0;
        memcpy(&cur_imm, op_ptr, 4);
        if (cur_imm == target_u32)
        {
            const uint32_t *dst = is_camera ? &lerp_u32 : is_window ? &stock_u32 : &accum_u32;
            if (mem_write(op_ptr, dst, 4, true))
                count_accum++;
        }
    }

    /* Hook the camera smooth-follow so its single iteration per frame is scaled
     * correctly (removes the high-FPS stutter the Bresenham loop caused). */
    uint8_t *cam = (uint8_t *)mem_rebase(0x00634ef0u);
    if (cam[0] == 0x55 && cam[1] == 0x8B && cam[2] == 0xEC &&
        cam[3] == 0x83 && cam[4] == 0xE4 && cam[5] == 0xF8)
    {
        g_orig_camera_follow = (PFN_CameraFollow)mem_hook_trampoline(
            cam, 6, (void *)(uintptr_t)hook_camera_follow
        );
        tz_log("fps: hooked camera smooth-follow at 0x00634EF0 for continuous high-FPS lerp");
    }
    else
    {
        tz_log("fps: WARNING - camera smooth-follow prologue mismatch, skipping hook");
    }

    tz_log("fps: high-FPS logic patches applied: fild=%d fisub=%d fimul=%d fiadd=%d idiv=%d accum=%d",
           count_fild, count_fisub, count_fimul, count_fiadd, count_idiv, count_accum);

    /* Fix Scaleform / Menu UI animation advance (0x0061b552):
     *   0x0061b552: mov eax, [0x0217b468]  -> redirect to &g_float_timestep
     *   0x0061b56a: fild dword [ebp-4]     -> fld dword [ebp-4] (DB 45 FC -> D9 45 FC)
     * Fixes fast menu feather and all Scaleform menu animations at >60 FPS! */
    uint8_t *sf_mov  = (uint8_t *)mem_rebase(0x0061b552u);
    uint8_t *sf_fild = (uint8_t *)mem_rebase(0x0061b56au);
    uint32_t sf_imm = 0;
    memcpy(&sf_imm, sf_mov + 1, 4);
    if (sf_mov[0] == 0xA1 && sf_imm == target_u32 &&
        sf_fild[0] == 0xDB && sf_fild[1] == 0x45 && sf_fild[2] == 0xFC)
    {
        uint8_t fld_op[3] = { 0xD9, 0x45, 0xFC };
        mem_write(sf_mov + 1, &float_u32, 4, true);
        mem_write(sf_fild, fld_op, 3, true);
        tz_log("fps: fixed Scaleform menu animation timing at 0x0061B552");
    }

    /* Event-UI flash movies: constant 60 Hz host rate, advanced by real ticks (both sites or neither) */
    uint8_t *mv_rate  = (uint8_t *)mem_rebase(0x0057dca0u);
    uint8_t *mv_accum = (uint8_t *)mem_rebase(0x0079ebc0u);
    static const uint8_t mv_accum_orig[9] = { 0xD9, 0x46, 0x54, 0xD8, 0x45, 0xFC, 0xD9, 0x5E, 0x54 };
    uint32_t mv_imm = 0;
    memcpy(&mv_imm, mv_rate + 2, 4);
    if (mv_rate[0] == 0xD9 && mv_rate[1] == 0x05 && mv_imm == float_u32 &&
        memcmp(mv_accum, mv_accum_orig, sizeof(mv_accum_orig)) == 0)
    {
        uint32_t host_u32 = (uint32_t)(uintptr_t)&g_movie_host_step;
        if (mem_install_call(mv_accum, (void *)(uintptr_t)movie_accum_stub, sizeof(mv_accum_orig)))
            mem_write(mv_rate + 2, &host_u32, 4, true);
        tz_log("fps: fixed event flash movie rate at 0x0057DCA0 / 0x0079EBC0");
    }
    else
    {
        tz_log("fps: WARNING - event flash movie sites mismatch, skipping");
    }

    /* Text scroller: 60 / timestep becomes 60 / 2 in its set-up (0x0061dca0), its conversion to the movie's
     * rate (0x0061fa9c) and its clock (0x0061cfb9), and the distance follows real time (all or none).
     * The first three were `fild [0x0217b468]`, already turned into `fld [g_float_timestep]` above. */
    static const uint32_t scroll_step_vas[] = { 0x0061dca0u, 0x0061fa9cu, 0x0061cfb9u };
    static const uint8_t scroll_dist_orig[9] = { 0xD9, 0x46, 0x34, 0x2B, 0x4E, 0x78, 0xD9, 0x5D, 0xF8 };
    uint8_t *scroll_dist = (uint8_t *)mem_rebase(0x0061fb43u);
    bool scroll_ok = memcmp(scroll_dist, scroll_dist_orig, sizeof(scroll_dist_orig)) == 0;
    for (size_t k = 0; k < sizeof(scroll_step_vas) / sizeof(scroll_step_vas[0]); k++)
    {
        const uint8_t *p = (const uint8_t *)mem_rebase(scroll_step_vas[k]);
        uint32_t imm = 0;
        memcpy(&imm, p + 2, 4);
        if (p[0] != 0xD9 || p[1] != 0x05 || imm != float_u32)
            scroll_ok = false;
    }
    if (scroll_ok && mem_install_call(scroll_dist, (void *)(uintptr_t)scroll_distance_stub, sizeof(scroll_dist_orig)))
    {
        uint32_t step_u32 = (uint32_t)(uintptr_t)&g_scroll_step;
        for (size_t k = 0; k < sizeof(scroll_step_vas) / sizeof(scroll_step_vas[0]); k++)
            mem_write((uint8_t *)mem_rebase(scroll_step_vas[k]) + 2, &step_u32, 4, true);
        tz_log("fps: text scroller follows real time (0x0061DCA0, 0x0061FA9C, 0x0061CFB9, 0x0061FB43)");
    }
    else
    {
        tz_log("fps: WARNING - text scroller sites mismatch, skipping");
    }

    /* Camera quakes set from scripts (the vibrator's update, 0x00636A40): the ramp to a new strength adds a
     * constant 1.0 per frame (0x00636AE6: fadd qword [0x00D97788]) against a length given in stock frames,
     * so a quake rose and died away fps/30 times too fast. It now adds the stock frames that really passed. */
    uint8_t *quake = (uint8_t *)mem_rebase(0x00636ae6u);
    uint32_t quake_one = (uint32_t)mem_rebase(0x00d97788u), quake_imm = 0;
    memcpy(&quake_imm, quake + 2, 4);
    if (quake[0] == 0xDC && quake[1] == 0x05 && quake_imm == quake_one)
    {
        uint8_t fadd_float[6] = { 0xD8, 0x05, 0, 0, 0, 0 };
        uint32_t frames_u32 = (uint32_t)(uintptr_t)&g_stock_frames;
        memcpy(fadd_float + 2, &frames_u32, 4);
        mem_write(quake, fadd_float, sizeof(fadd_float), true);
        tz_log("fps: script camera quakes follow real time (0x00636AE6)");
    }
    else
    {
        tz_log("fps: WARNING - script camera quake site mismatch, skipping");
    }

    /* Fix CCharacterController::updateAction hardcoded 1/30.0f (0x00d97fa8)
     * at 0x006ae0d0 (field) and 0x006ea2a5 (battle/AI) -> redirect operand to
     * g_scaled_ft (0x021308c0 = dt_sec * timeScale). Never mutates .rdata! */
    static const uint32_t cc_dt_vas[] = { 0x006ae0d0u, 0x006ea2a5u };
    uint32_t dt30_va = (uint32_t)mem_rebase(0x00d97fa8u);
    uint32_t scaled_ft_va = (uint32_t)(uintptr_t)g_scaled_ft;
    int count_cc = 0;
    for (size_t k = 0; k < 2; k++)
    {
        uint8_t *p = (uint8_t *)mem_rebase(cc_dt_vas[k]);
        uint32_t imm = 0;
        memcpy(&imm, p + 2, 4);
        if (p[0] == 0xD9 && p[1] == 0x05 && imm == dt30_va)
        {
            if (mem_write(p + 2, &scaled_ft_va, 4, true))
                count_cc++;
        }
    }
    tz_log("fps: fixed CCharacterController hardcoded 1/30 dt sites: %d/2", count_cc);
}

bool fps_init(void)
{
    QueryPerformanceFrequency(&g_qpc_freq);
    if (g_qpc_freq.QuadPart == 0)
        g_qpc_freq.QuadPart = 10000000;

    if (timeBeginPeriod(1) == TIMERR_NOERROR)
        g_timer_period_set = true;

    /* 1. Locate calcFrameTime via unique 28-byte signature */
    static const uint8_t sig_calc_ft[] = {
        0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x56, 0x8B,
        0x35, 0x00, 0x00, 0x00, 0x00, 0x57, 0x68, 0x00,
        0x00, 0x00, 0x00, 0xFF, 0xD6, 0xA1, 0x00, 0x00,
        0x00, 0x00, 0xD9, 0x40, 0xFC
    };
    static const char mask_calc_ft[] = "xxxxxxxxx????xx????xxx????xxx";

    uint8_t *calc_ft_addr = (uint8_t *)mem_scan(sig_calc_ft, mask_calc_ft, sizeof(sig_calc_ft));
    if (!calc_ft_addr)
    {
        tz_log("fps: ERROR - could not locate calcFrameTime signature!");
        return false;
    }
    tz_log("fps: found calcFrameTime at %p", (void *)calc_ft_addr);

    /* Extract timeScale CS & stack ptr directly from matched operands */
    uint32_t cs_addr = 0, stack_addr = 0;
    memcpy(&cs_addr,    calc_ft_addr + 0x0F, 4);
    memcpy(&stack_addr, calc_ft_addr + 0x16, 4);
    g_timescale_cs  = (CRITICAL_SECTION *)(uintptr_t)cs_addr;
    g_timescale_end = (volatile uintptr_t *)(uintptr_t)stack_addr;

    g_timestep1       = (volatile uint32_t *)mem_rebase(0x0217b464u);
    g_timestep2       = (volatile uint32_t *)mem_rebase(0x0217b468u);
    g_update_time1    = (volatile float    *)mem_rebase(0x021308b0u);
    g_update_time2    = (volatile float    *)mem_rebase(0x0213089cu);
    g_scaled_ft       = (volatile float    *)mem_rebase(0x021308c0u);
    g_raw_ft          = (volatile float    *)mem_rebase(0x021308c4u);
    g_phys_ft         = (volatile float    *)mem_rebase(0x00d562d8u);
    g_in_cutscene     = (volatile uint8_t  *)mem_rebase(0x0213031cu);
    g_main_wait_qpc   = (volatile int64_t  *)mem_rebase(0x02130948u);

    find_movie_state();

    /* Unprotect .rdata float once (frameTimePhys has 1 xref in Bullet Physics) */
    mem_make_writable((void *)g_phys_ft, sizeof(float));

    /* Hook calcFrameTime */
    if (!mem_install_jmp(calc_ft_addr, (void *)(uintptr_t)hook_calc_frame_time, 6))
    {
        tz_log("fps: ERROR - failed to hook calcFrameTime");
        return false;
    }

    /* 2. Locate and hook render-thread software limiter (0x00990f40) */
    static const uint8_t sig_render_lim[] = {
        0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC,
        0x14, 0x83, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x01,
        0x53, 0x56, 0x57, 0x0F, 0x82
    };
    static const char mask_render_lim[] = "xxxxxxxxxxx????xxxxxx";

    void *render_lim_addr = mem_scan(sig_render_lim, mask_render_lim, sizeof(sig_render_lim));
    if (render_lim_addr)
    {
        mem_install_jmp(render_lim_addr, (void *)(uintptr_t)hook_render_frame_limiter, 6);
        tz_log("fps: hooked render-thread frame limiter at %p", render_lim_addr);
    }
    else
    {
        tz_log("fps: WARNING - render-thread limiter signature not found");
    }

    /* 3. Locate and hook main-thread software limiter (0x00992f30) */
    static const uint8_t sig_main_lim[] = {
        0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x14, 0x53, 0x56,
        0x57, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3D,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x84
    };
    static const char mask_main_lim[] = "xxxxxxxxxx????xx????xxx";

    uint8_t *main_lim_addr = (uint8_t *)mem_scan(sig_main_lim, mask_main_lim, sizeof(sig_main_lim));
    if (main_lim_addr)
    {
        int32_t rel = 0;
        memcpy(&rel, main_lim_addr + 10, 4);
        g_main_limiter_precall = (PFN_Void)(main_lim_addr + 14 + rel);
        mem_install_jmp(main_lim_addr, (void *)(uintptr_t)hook_main_frame_limiter, 6);
        tz_log("fps: hooked main-thread frame limiter at %p (precall=%p)",
               (void *)main_lim_addr, (void *)(uintptr_t)g_main_limiter_precall);
    }
    else
    {
        tz_log("fps: WARNING - main-thread limiter signature not found");
    }

    /* 4. Patch the 96 x87 float-timestep sites + 5 idiv velocity sites for >60 FPS */
    if (g_cfg.fix_high_fps_logic)
    {
        patch_high_fps_timestep_sites((uintptr_t)g_timestep2);
    }

    /* 5. Hook GetConfigProfileInt (0x006c58d0) & SetConfigProfileInt (0x006c5a30)
     *    so CONFIG_PROFILE_PARAMETER_ID_FRAMES_PER_SECOND (param_id == 2) works! */
    static const uint8_t sig_get_cfg[] = {
        0x55, 0x8B, 0xEC, 0x8B, 0x55, 0x0C, 0x8B, 0x0D,
        0x00, 0x00, 0x00, 0x00, 0x33, 0xC0, 0x83, 0xFA, 0x19
    };
    static const char mask_get_cfg[] = "xxxxxxxx????xxxxx";

    void *get_cfg_addr = mem_scan(sig_get_cfg, mask_get_cfg, sizeof(sig_get_cfg));
    if (get_cfg_addr)
    {
        g_orig_get_cfg_int = (PFN_GetConfigProfileInt)mem_hook_trampoline(
            get_cfg_addr, 6, (void *)(uintptr_t)hook_get_config_profile_int
        );
        tz_log("fps: hooked GetConfigProfileInt at %p", get_cfg_addr);
    }

    static const uint8_t sig_set_cfg[] = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x0C, 0x8B, 0x0D,
        0x00, 0x00, 0x00, 0x00, 0x83, 0xF8, 0x19, 0x0F, 0x87
    };
    static const char mask_set_cfg[] = "xxxxxxxx????xxxxx";

    void *set_cfg_addr = mem_scan(sig_set_cfg, mask_set_cfg, sizeof(sig_set_cfg));
    if (set_cfg_addr)
    {
        g_orig_set_cfg_int = (PFN_SetConfigProfileInt)mem_hook_trampoline(
            set_cfg_addr, 6, (void *)(uintptr_t)hook_set_config_profile_int
        );
        tz_log("fps: hooked SetConfigProfileInt at %p", set_cfg_addr);
    }

    /* 6. Hook Lua f_parser (0x00874720) for the scripts we change */
    uint8_t *fparser_addr = (uint8_t *)mem_rebase(0x00874720u);
    if (fparser_addr[0] == 0x55 && fparser_addr[1] == 0x8B && fparser_addr[2] == 0xEC &&
        fparser_addr[3] == 0x83 && fparser_addr[4] == 0xE4 && fparser_addr[5] == 0xF8)
    {
        g_orig_lua_fparser = (PFN_LuaFParser)mem_hook_trampoline(
            fparser_addr, 6, (void *)(uintptr_t)hook_lua_fparser
        );
        tz_log("fps: hooked Lua f_parser at %p ", (void *)fparser_addr);
    }

    tz_log("fps: initialized (limit=%d, cutscene_fps=%d)",
           config_gameplay_fps(), g_cfg.cutscene_fps);
    return true;
}

void fps_shutdown(void)
{
    if (g_timer_period_set)
    {
        timeEndPeriod(1);
        g_timer_period_set = false;
    }
}
