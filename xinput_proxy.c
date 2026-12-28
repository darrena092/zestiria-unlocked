/*
 * Full, lazy-loaded xinput1_3.dll proxy.
 * Never calls LoadLibrary inside DllMain (avoids Windows loader-lock deadlocks).
 */
#include "common.h"
#include "autotest.h"
#include <xinput.h>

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

    char sys_path[MAX_PATH];
    UINT n = GetSystemDirectoryA(sys_path, MAX_PATH - 20);
    if (n == 0 || n >= MAX_PATH - 20)
        return TRUE;

    lstrcatA(sys_path, "\\xinput1_3.dll");
    g_real_xinput = LoadLibraryA(sys_path);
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

DWORD WINAPI XInputGetState(DWORD dwUserIndex, XINPUT_STATE *pState)
{
    if (autotest_fill_xinput_state(dwUserIndex, pState))
        return ERROR_SUCCESS;
    ensure_xinput_loaded();
    return p_GetState ? p_GetState(dwUserIndex, pState) : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputSetState(DWORD dwUserIndex, XINPUT_VIBRATION *pVibration)
{
    ensure_xinput_loaded();
    return p_SetState ? p_SetState(dwUserIndex, pVibration) : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputGetCapabilities(DWORD dwUserIndex, DWORD dwFlags, XINPUT_CAPABILITIES *pCaps)
{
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
    ensure_xinput_loaded();
    return p_GetCaps ? p_GetCaps(dwUserIndex, dwFlags, pCaps) : ERROR_DEVICE_NOT_CONNECTED;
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
    if (autotest_fill_xinput_state(dwUserIndex, pState))
        return ERROR_SUCCESS;
    ensure_xinput_loaded();
    return p_GetStateEx ? p_GetStateEx(dwUserIndex, pState) : ERROR_DEVICE_NOT_CONNECTED;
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
