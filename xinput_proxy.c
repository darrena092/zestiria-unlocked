/*
 * Full, lazy-loaded xinput1_3.dll proxy.
 * Never calls LoadLibrary inside DllMain (avoids Windows loader-lock deadlocks).
 */
#include "common.h"
#include "autotest.h"
#include "config.h"
#include "dualsense.h"
#include "active_input.h"
#include "steam_pad_info.h"
#include <xinput.h>
#include <stdio.h>
#include <string.h>

typedef DWORD (WINAPI *PFN_XInputGetState)(DWORD, XINPUT_STATE *);
typedef DWORD (WINAPI *PFN_XInputSetState)(DWORD, XINPUT_VIBRATION *);
typedef DWORD (WINAPI *PFN_XInputGetCapabilities)(DWORD, DWORD, XINPUT_CAPABILITIES *);
typedef void  (WINAPI *PFN_XInputEnable)(BOOL);
typedef DWORD (WINAPI *PFN_XInputGetDSoundAudioDeviceGuids)(DWORD, GUID *, GUID *);
typedef DWORD (WINAPI *PFN_XInputGetBatteryInformation)(DWORD, BYTE, XINPUT_BATTERY_INFORMATION *);
typedef DWORD (WINAPI *PFN_XInputGetKeystroke)(DWORD, DWORD, PXINPUT_KEYSTROKE);
typedef DWORD (WINAPI *PFN_XInputGetStateEx)(DWORD, XINPUT_STATE *);
typedef DWORD (WINAPI *PFN_XInputWaitForGuideButton)(DWORD, DWORD, LPVOID);
typedef DWORD (WINAPI *PFN_XInputCancelGuideButtonWait)(DWORD);
typedef DWORD (WINAPI *PFN_XInputPowerOffController)(DWORD);

static INIT_ONCE g_xinput_once = INIT_ONCE_STATIC_INIT;
static HMODULE g_real_xinput = NULL;

static PFN_XInputGetState                  p_GetState = NULL;
static PFN_XInputSetState                  p_SetState = NULL;
static PFN_XInputGetCapabilities           p_GetCaps = NULL;
static PFN_XInputEnable                    p_Enable = NULL;
static PFN_XInputGetDSoundAudioDeviceGuids p_GetDSoundGuids = NULL;
static PFN_XInputGetBatteryInformation     p_GetBattery = NULL;
static PFN_XInputGetKeystroke              p_GetKeystroke = NULL;
static PFN_XInputGetStateEx                p_GetStateEx = NULL;
static PFN_XInputWaitForGuideButton        p_WaitGuide = NULL;
static PFN_XInputCancelGuideButtonWait     p_CancelGuide = NULL;
static PFN_XInputPowerOffController        p_PowerOff = NULL;

static BOOL CALLBACK load_real_xinput_once(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once; (void)param; (void)ctx;

    char sys_dir[MAX_PATH], sys_path[MAX_PATH + 20];
    UINT n = GetSystemDirectoryA(sys_dir, sizeof(sys_dir));
    if (n == 0 || n >= sizeof(sys_dir))
        return TRUE;

    /* 1.4 first, as the game's SDL does. In a Proton prefix, system xinput1_3.dll is
     * often Microsoft's own from the DirectX installer, which sees no pads there. */
    snprintf(sys_path, sizeof(sys_path), "%s\\xinput1_4.dll", sys_dir);
    g_real_xinput = LoadLibraryA(sys_path);
    if (!g_real_xinput)
    {
        snprintf(sys_path, sizeof(sys_path), "%s\\xinput1_3.dll", sys_dir);
        g_real_xinput = LoadLibraryA(sys_path);
    }
    if (!g_real_xinput)
    {
        tz_log("xinput: failed to load real %s (err=%lu)", sys_path, GetLastError());
        return TRUE;
    }

    p_GetState       = (PFN_XInputGetState)(void *)GetProcAddress(g_real_xinput, "XInputGetState");
    p_SetState       = (PFN_XInputSetState)(void *)GetProcAddress(g_real_xinput, "XInputSetState");
    p_GetCaps        = (PFN_XInputGetCapabilities)(void *)GetProcAddress(g_real_xinput, "XInputGetCapabilities");
    p_Enable         = (PFN_XInputEnable)(void *)GetProcAddress(g_real_xinput, "XInputEnable");
    p_GetDSoundGuids = (PFN_XInputGetDSoundAudioDeviceGuids)(void *)GetProcAddress(g_real_xinput, "XInputGetDSoundAudioDeviceGuids");
    p_GetBattery     = (PFN_XInputGetBatteryInformation)(void *)GetProcAddress(g_real_xinput, "XInputGetBatteryInformation");
    p_GetKeystroke   = (PFN_XInputGetKeystroke)(void *)GetProcAddress(g_real_xinput, "XInputGetKeystroke");
    p_GetStateEx     = (PFN_XInputGetStateEx)(void *)GetProcAddress(g_real_xinput, (LPCSTR)100);
    p_WaitGuide      = (PFN_XInputWaitForGuideButton)(void *)GetProcAddress(g_real_xinput, (LPCSTR)101);
    p_CancelGuide    = (PFN_XInputCancelGuideButtonWait)(void *)GetProcAddress(g_real_xinput, (LPCSTR)102);
    p_PowerOff       = (PFN_XInputPowerOffController)(void *)GetProcAddress(g_real_xinput, (LPCSTR)103);

    tz_log("xinput: lazy-loaded real %s", sys_path);
    return TRUE;
}

static void ensure_xinput_loaded(void)
{
    InitOnceExecuteOnce(&g_xinput_once, load_real_xinput_once, NULL, NULL);
}

/* --- Steam Input: which physical pad is behind the virtual Xbox pad --- */

#define STEAM_INFO_CHECK_MS 3000 /* same interval as SDL */

static SRWLOCK g_steam_lock = SRWLOCK_INIT;

static bool steam_pad_check_locked(void)
{
    static char path[MAX_PATH + 4];
    static bool first = true, is_ps = false;
    static DWORD last_check = 0;
    static FILETIME last_write;
    static char text[8192];

    DWORD now = GetTickCount();
    if (!first && now - last_check < STEAM_INFO_CHECK_MS)
        return is_ps;
    last_check = now;

    if (first)
    {
        first = false;
        char env[MAX_PATH] = {0};
        DWORD n = GetEnvironmentVariableA("SteamVirtualGamepadInfo", env, sizeof(env));
        if (n == 0 || n >= sizeof(env))
        {
            tz_log("input: SteamVirtualGamepadInfo is not set");
            return false;
        }
        /* Under Proton this may be a Unix path; Z: is the Unix root there */
        snprintf(path, sizeof(path), "%s%s", env[0] == '/' ? "Z:" : "", env);
        tz_log("input: SteamVirtualGamepadInfo=%s", env);
    }
    if (!path[0])
        return false;

    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad) ||
        CompareFileTime(&fad.ftLastWriteTime, &last_write) == 0)
        return is_ps;

    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return is_ps;
    DWORD len = 0;
    BOOL ok = ReadFile(f, text, sizeof(text), &len, NULL);
    CloseHandle(f);
    if (!ok)
        return is_ps;
    last_write = fad.ftLastWriteTime;

    SteamPadInfo info;
    steam_pad_info_parse(text, len, &info);
    is_ps = steam_pad_info_vid_for(&info, (unsigned)g_cfg.dualsense_slot) == 0x054C;

    tz_log("input: Steam pad info: %lu bytes, %d slot(s), XInput slot %d is %s",
           len, info.count, g_cfg.dualsense_slot, is_ps ? "PlayStation" : "not PlayStation");
    for (int i = 0; i < STEAM_PAD_MAX_SLOTS; i++)
    {
        if (info.slot[i].vid)
            tz_log("input:   Steam slot %d: VID=%04X PID=%04X", i, info.slot[i].vid, info.slot[i].pid);
    }
    return is_ps;
}

static bool steam_pad_is_playstation(void)
{
    AcquireSRWLockExclusive(&g_steam_lock);
    bool ps = steam_pad_check_locked();
    ReleaseSRWLockExclusive(&g_steam_lock);
    return ps;
}

/* --- Two controllers on one slot: the one last used wins --- */

typedef enum { SRC_XINPUT = 0, SRC_DUALSENSE = 1, SRC_COUNT } PadSource;

/* Polling an empty XInput slot is slow on Windows, so while the DualSense covers
 * the slot a missing pad is only looked for this often. */
#define XINPUT_ABSENT_RETRY_MS 2000

static SRWLOCK          g_slot_lock = SRWLOCK_INIT;
static PadSource        g_active_src = SRC_DUALSENSE; /* default when both are idle */
static XINPUT_GAMEPAD   g_prev_pad[SRC_COUNT];
static XINPUT_GAMEPAD   g_last_returned;
static DWORD            g_slot_packet = 1;
static bool             g_xinput_absent = false;
static DWORD            g_xinput_absent_tick = 0;
static XINPUT_VIBRATION g_last_vibration;
static volatile LONG    g_family = TZ_INPUT_FAMILY_XBOX;

int tz_input_active_family(void)
{
    return (int)InterlockedCompareExchange(&g_family, 0, 0);
}

static void set_family(bool playstation)
{
    LONG fam = playstation ? TZ_INPUT_FAMILY_PLAYSTATION : TZ_INPUT_FAMILY_XBOX;
    if (InterlockedExchange(&g_family, fam) != fam && g_cfg.debug_input)
        tz_log("input: active controller family is now %s", playstation ? "PlayStation" : "Xbox");
}

static bool stick_moved(SHORT x, SHORT y, int deadzone)
{
    return x > deadzone || x < -deadzone || y > deadzone || y < -deadzone;
}

/* Did the player just start doing something on this pad? Only new input counts, so
 * a held trigger or a drifting stick cannot keep the slot from the other pad. */
static bool has_new_input(const XINPUT_GAMEPAD *old, const XINPUT_GAMEPAD *cur)
{
    const int t = XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
    const int dl = XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, dr = XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE;
    return (cur->wButtons & ~old->wButtons) != 0 ||
           (cur->bLeftTrigger > t && old->bLeftTrigger <= t) ||
           (cur->bRightTrigger > t && old->bRightTrigger <= t) ||
           (stick_moved(cur->sThumbLX, cur->sThumbLY, dl) && !stick_moved(old->sThumbLX, old->sThumbLY, dl)) ||
           (stick_moved(cur->sThumbRX, cur->sThumbRY, dr) && !stick_moved(old->sThumbRX, old->sThumbRY, dr));
}

/* pfn is the real XInputGetState or XInputGetStateEx */
static DWORD get_slot_state(PFN_XInputGetState pfn, DWORD user_index, XINPUT_STATE *out)
{
    if ((int)user_index != g_cfg.dualsense_slot || !out)
        return pfn ? pfn(user_index, out) : ERROR_DEVICE_NOT_CONNECTED;

    XINPUT_STATE st[SRC_COUNT];
    bool ok[SRC_COUNT] = { false, false };
    memset(st, 0, sizeof(st));

    ok[SRC_DUALSENSE] = dualsense_get_state(user_index, &st[SRC_DUALSENSE]);

    DWORD now = GetTickCount();
    DWORD err = ERROR_DEVICE_NOT_CONNECTED;
    AcquireSRWLockShared(&g_slot_lock);
    bool skip = ok[SRC_DUALSENSE] && g_xinput_absent && now - g_xinput_absent_tick < XINPUT_ABSENT_RETRY_MS;
    ReleaseSRWLockShared(&g_slot_lock);
    if (pfn && !skip)
    {
        err = pfn(user_index, &st[SRC_XINPUT]);
        ok[SRC_XINPUT] = (err == ERROR_SUCCESS);
        if (!ok[SRC_XINPUT])
            memset(&st[SRC_XINPUT], 0, sizeof(st[SRC_XINPUT]));
    }

    AcquireSRWLockExclusive(&g_slot_lock);

    if (!skip)
    {
        g_xinput_absent = !ok[SRC_XINPUT];
        g_xinput_absent_tick = now;
    }

    PadSource was = g_active_src, other = (was == SRC_XINPUT) ? SRC_DUALSENSE : SRC_XINPUT;
    if (ok[other] &&
        (!ok[was] || (has_new_input(&g_prev_pad[other], &st[other].Gamepad) &&
                      !has_new_input(&g_prev_pad[was], &st[was].Gamepad))))
        g_active_src = other;
    for (int i = 0; i < SRC_COUNT; i++)
        g_prev_pad[i] = st[i].Gamepad;

    PadSource src = g_active_src;
    if (!ok[src])
    {
        ReleaseSRWLockExclusive(&g_slot_lock);
        return err; /* nothing connected */
    }

    *out = st[src];
    /* One continuous packet number across both pads */
    if (memcmp(&g_last_returned, &out->Gamepad, sizeof(g_last_returned)) != 0)
    {
        g_last_returned = out->Gamepad;
        g_slot_packet++;
    }
    out->dwPacketNumber = g_slot_packet;
    XINPUT_VIBRATION vib = g_last_vibration;
    ReleaseSRWLockExclusive(&g_slot_lock);

    if (src != was)
    {
        /* Move any running rumble along with the player */
        XINPUT_VIBRATION off = { 0, 0 };
        dualsense_set_state(user_index, src == SRC_DUALSENSE ? &vib : &off);
        if (p_SetState && ok[SRC_XINPUT])
            p_SetState(user_index, src == SRC_XINPUT ? &vib : &off);
        if (g_cfg.debug_input)
            tz_log("input: slot %lu now uses the %s", user_index,
                   src == SRC_DUALSENSE ? "DualSense" : "XInput pad");
    }

    bool steam_ps = steam_pad_is_playstation();
    set_family(src == SRC_DUALSENSE || steam_ps);
    return ERROR_SUCCESS;
}

static bool slot_uses_dualsense(DWORD user_index)
{
    if ((int)user_index != g_cfg.dualsense_slot || !dualsense_is_active())
        return false;
    AcquireSRWLockShared(&g_slot_lock);
    bool ds = (g_active_src == SRC_DUALSENSE);
    ReleaseSRWLockShared(&g_slot_lock);
    return ds;
}

/* The autotest pad overrides everything, but discovery and the prompt family still
 * run so that headless tests can cover them. */
static bool autotest_state(DWORD user_index, XINPUT_STATE *pState)
{
    if (!autotest_fill_xinput_state(user_index, pState))
        return false;
    dualsense_ensure_started();
    bool steam_ps = steam_pad_is_playstation();
    set_family(steam_ps || dualsense_is_active());
    return true;
}

DWORD WINAPI XInputGetState(DWORD dwUserIndex, XINPUT_STATE *pState)
{
    if (autotest_state(dwUserIndex, pState))
        return ERROR_SUCCESS;
    ensure_xinput_loaded();
    return get_slot_state(p_GetState, dwUserIndex, pState);
}

DWORD WINAPI XInputSetState(DWORD dwUserIndex, XINPUT_VIBRATION *pVibration)
{
    /* A headless test must not shake the controller on the user's desk */
    if (autotest_is_active() && dwUserIndex == 0)
        return ERROR_SUCCESS;
    ensure_xinput_loaded();
    if ((int)dwUserIndex == g_cfg.dualsense_slot && pVibration)
    {
        AcquireSRWLockExclusive(&g_slot_lock);
        g_last_vibration = *pVibration;
        ReleaseSRWLockExclusive(&g_slot_lock);
    }
    if (slot_uses_dualsense(dwUserIndex) && dualsense_set_state(dwUserIndex, pVibration))
        return ERROR_SUCCESS;
    return p_SetState ? p_SetState(dwUserIndex, pVibration) : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputGetCapabilities(DWORD dwUserIndex, DWORD dwFlags, XINPUT_CAPABILITIES *pCaps)
{
    /* SDL asks for this first and only polls a pad that reports capabilities */
    dualsense_ensure_started();
    if (autotest_is_active() && dwUserIndex == 0 && pCaps)
    {
        memset(pCaps, 0, sizeof(*pCaps));
        pCaps->Type = XINPUT_DEVTYPE_GAMEPAD;
        pCaps->SubType = XINPUT_DEVSUBTYPE_GAMEPAD;
        pCaps->Gamepad.wButtons = 0xF3FF;
        pCaps->Gamepad.bLeftTrigger = 0xFF;
        pCaps->Gamepad.bRightTrigger = 0xFF;
        pCaps->Gamepad.sThumbLX = -1;
        pCaps->Gamepad.sThumbLY = -1;
        pCaps->Gamepad.sThumbRX = -1;
        pCaps->Gamepad.sThumbRY = -1;
        return ERROR_SUCCESS;
    }
    if (slot_uses_dualsense(dwUserIndex) && dualsense_get_capabilities(dwUserIndex, dwFlags, pCaps))
        return ERROR_SUCCESS;
    ensure_xinput_loaded();
    DWORD err = p_GetCaps ? p_GetCaps(dwUserIndex, dwFlags, pCaps) : ERROR_DEVICE_NOT_CONNECTED;
    if (err != ERROR_SUCCESS && dualsense_get_capabilities(dwUserIndex, dwFlags, pCaps))
        return ERROR_SUCCESS; /* the last used XInput pad is gone, the DualSense is not */
    return err;
}

void WINAPI XInputEnable(BOOL enable)
{
    ensure_xinput_loaded();
    if (p_Enable)
        p_Enable(enable);
}

DWORD WINAPI XInputGetDSoundAudioDeviceGuids(DWORD dwUserIndex, GUID *pRender, GUID *pCapture)
{
    ensure_xinput_loaded();
    return p_GetDSoundGuids ? p_GetDSoundGuids(dwUserIndex, pRender, pCapture) : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputGetBatteryInformation(DWORD dwUserIndex, BYTE devType, XINPUT_BATTERY_INFORMATION *pBattery)
{
    ensure_xinput_loaded();
    return p_GetBattery ? p_GetBattery(dwUserIndex, devType, pBattery) : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputGetKeystroke(DWORD dwUserIndex, DWORD dwReserved, PXINPUT_KEYSTROKE pKeystroke)
{
    ensure_xinput_loaded();
    return p_GetKeystroke ? p_GetKeystroke(dwUserIndex, dwReserved, pKeystroke) : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputGetStateEx(DWORD dwUserIndex, XINPUT_STATE *pState)
{
    if (autotest_state(dwUserIndex, pState))
        return ERROR_SUCCESS;
    ensure_xinput_loaded();
    return get_slot_state(p_GetStateEx, dwUserIndex, pState);
}

DWORD WINAPI XInputWaitForGuideButton(DWORD dwUserIndex, DWORD dwFlag, LPVOID pVoid)
{
    ensure_xinput_loaded();
    return p_WaitGuide ? p_WaitGuide(dwUserIndex, dwFlag, pVoid) : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputCancelGuideButtonWait(DWORD dwUserIndex)
{
    ensure_xinput_loaded();
    return p_CancelGuide ? p_CancelGuide(dwUserIndex) : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputPowerOffController(DWORD dwUserIndex)
{
    ensure_xinput_loaded();
    return p_PowerOff ? p_PowerOff(dwUserIndex) : ERROR_DEVICE_NOT_CONNECTED;
}
