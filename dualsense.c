/*
 * Tales of Zestiria Unified Patch - Native DualSense (PS5) Support
 *
 * Talks to the controller over the Windows HID stack (SetupAPI + hid.dll +
 * overlapped ReadFile/WriteFile). Wine/Proton implements the same stack on top of
 * Linux hidraw, so one code path covers both.
 *
 * One I/O thread finds the controller and owns its handle: it alone reads reports
 * and writes rumble. The game thread only copies the latest state and stores the
 * requested motor values, so it never waits on the device.
 *
 * Report layouts live in dualsense_parse.c.
 */

#include "dualsense.h"
#include "dualsense_parse.h"
#include "config.h"

#include <xinput.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <string.h>

#define DS_VID          0x054C
#define DS_PID          0x0CE6  /* DualSense */
#define DS_PID_EDGE     0x0DF2  /* DualSense Edge */

/* Feature report with firmware info. Reading it also switches a Bluetooth pad from
 * the short 0x01 report to full 0x31 reports (SDL_hidapi_ps5.c, InitDevice). */
#define DS_FEATURE_FIRMWARE_INFO        0x20
#define DS_FEATURE_FIRMWARE_INFO_SIZE   64
#define DS_FIRMWARE_UPDATE_VERSION_OFF  44

#define DS_RETRY_MIN_MS   1000
#define DS_RETRY_MAX_MS   5000

/* Motors are stopped if the game has not polled its controller for this long. The
 * I/O thread is killed before we hear about process exit, so this is what silences
 * the pad while the game is quitting (it also covers long loading stalls). */
#define DS_POLL_TIMEOUT_MS 250

#define DS_IO_BUF_SIZE    1024

_Static_assert(DS_BTN_CROSS == XINPUT_GAMEPAD_A && DS_BTN_TRIANGLE == XINPUT_GAMEPAD_Y &&
               DS_BTN_BACK == XINPUT_GAMEPAD_BACK && DS_BTN_START == XINPUT_GAMEPAD_START &&
               DS_BTN_L3 == XINPUT_GAMEPAD_LEFT_THUMB && DS_BTN_L1 == XINPUT_GAMEPAD_LEFT_SHOULDER &&
               DS_BTN_DPAD_RIGHT == XINPUT_GAMEPAD_DPAD_RIGHT,
               "DS_BTN_* must match XINPUT_GAMEPAD_*");

typedef HDEVINFO (WINAPI *PFN_SetupDiGetClassDevsA)(const GUID *, PCSTR, HWND, DWORD);
typedef BOOL     (WINAPI *PFN_SetupDiEnumDeviceInterfaces)(HDEVINFO, PSP_DEVINFO_DATA, const GUID *, DWORD, PSP_DEVICE_INTERFACE_DATA);
typedef BOOL     (WINAPI *PFN_SetupDiGetDeviceInterfaceDetailA)(HDEVINFO, PSP_DEVICE_INTERFACE_DATA, PSP_DEVICE_INTERFACE_DETAIL_DATA_A, DWORD, PDWORD, PSP_DEVINFO_DATA);
typedef BOOL     (WINAPI *PFN_SetupDiDestroyDeviceInfoList)(HDEVINFO);
typedef void     (WINAPI *PFN_HidD_GetHidGuid)(GUID *);
typedef BOOLEAN  (WINAPI *PFN_HidD_GetAttributes)(HANDLE, PHIDD_ATTRIBUTES);
typedef BOOLEAN  (WINAPI *PFN_HidD_GetPreparsedData)(HANDLE, PHIDP_PREPARSED_DATA *);
typedef BOOLEAN  (WINAPI *PFN_HidD_FreePreparsedData)(PHIDP_PREPARSED_DATA);
typedef BOOLEAN  (WINAPI *PFN_HidD_GetFeature)(HANDLE, PVOID, ULONG);
typedef NTSTATUS (WINAPI *PFN_HidP_GetCaps)(PHIDP_PREPARSED_DATA, PHIDP_CAPS);

static struct {
    PFN_SetupDiGetClassDevsA             GetClassDevsA;
    PFN_SetupDiEnumDeviceInterfaces      EnumDeviceInterfaces;
    PFN_SetupDiGetDeviceInterfaceDetailA GetDeviceInterfaceDetailA;
    PFN_SetupDiDestroyDeviceInfoList     DestroyDeviceInfoList;
    PFN_HidD_GetHidGuid                  GetHidGuid;
    PFN_HidD_GetAttributes               GetAttributes;
    PFN_HidD_GetPreparsedData            GetPreparsedData;
    PFN_HidD_FreePreparsedData           FreePreparsedData;
    PFN_HidD_GetFeature                  GetFeature;
    PFN_HidP_GetCaps                     GetCaps;
} g_api;

static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static HANDLE g_thread = NULL;
static HANDLE g_stop_event = NULL;    /* manual reset */
static HANDLE g_rumble_event = NULL;  /* auto reset: requested motors changed */
static HANDLE g_done_event = NULL;    /* manual reset: I/O thread has cleaned up */

/* Shared with the game thread */
static SRWLOCK g_state_lock = SRWLOCK_INIT;
static DsPadState g_state;
static uint32_t g_packet = 0;
static volatile LONG g_connected = 0;
static volatile LONG g_requested_motors = 0;  /* low << 8 | high */
static volatile LONG g_last_poll_tick = 0;

/* The open controller; only the I/O thread touches it */
typedef struct {
    HANDLE      handle;
    DsTransport transport;
    USHORT      pid;
    DWORD       input_len;
    DWORD       output_len;
    DWORD       feature_len;
    bool        vibration_v2;
    uint8_t     bt_seq;
} DsDevice;

/* --- Discovery --- */

static bool resolve_hid_apis(void)
{
    HMODULE sa = LoadLibraryA("setupapi.dll");
    HMODULE hid = LoadLibraryA("hid.dll");
    if (!sa || !hid)
        return false;

    g_api.GetClassDevsA             = (PFN_SetupDiGetClassDevsA)(void *)GetProcAddress(sa, "SetupDiGetClassDevsA");
    g_api.EnumDeviceInterfaces      = (PFN_SetupDiEnumDeviceInterfaces)(void *)GetProcAddress(sa, "SetupDiEnumDeviceInterfaces");
    g_api.GetDeviceInterfaceDetailA = (PFN_SetupDiGetDeviceInterfaceDetailA)(void *)GetProcAddress(sa, "SetupDiGetDeviceInterfaceDetailA");
    g_api.DestroyDeviceInfoList     = (PFN_SetupDiDestroyDeviceInfoList)(void *)GetProcAddress(sa, "SetupDiDestroyDeviceInfoList");
    g_api.GetHidGuid                = (PFN_HidD_GetHidGuid)(void *)GetProcAddress(hid, "HidD_GetHidGuid");
    g_api.GetAttributes             = (PFN_HidD_GetAttributes)(void *)GetProcAddress(hid, "HidD_GetAttributes");
    g_api.GetPreparsedData          = (PFN_HidD_GetPreparsedData)(void *)GetProcAddress(hid, "HidD_GetPreparsedData");
    g_api.FreePreparsedData         = (PFN_HidD_FreePreparsedData)(void *)GetProcAddress(hid, "HidD_FreePreparsedData");
    g_api.GetFeature                = (PFN_HidD_GetFeature)(void *)GetProcAddress(hid, "HidD_GetFeature");
    g_api.GetCaps                   = (PFN_HidP_GetCaps)(void *)GetProcAddress(hid, "HidP_GetCaps");

    return g_api.GetClassDevsA && g_api.EnumDeviceInterfaces && g_api.GetDeviceInterfaceDetailA &&
           g_api.DestroyDeviceInfoList && g_api.GetHidGuid && g_api.GetAttributes &&
           g_api.GetPreparsedData && g_api.FreePreparsedData && g_api.GetFeature && g_api.GetCaps;
}

/* Accept paths naming Sony's vendor id, without opening anything. */
static bool path_is_sony(const char *path)
{
    char lower[512];
    size_t n = 0;
    for (; path[n] && n + 1 < sizeof(lower); n++)
        lower[n] = (path[n] >= 'A' && path[n] <= 'Z') ? (char)(path[n] + 32) : path[n];
    lower[n] = '\0';

    /* Bluetooth paths on Windows spell it vid&0002054c (source prefix + vendor id).
     * "&ig_" marks a pad that is already presented as an XInput device. */
    return (strstr(lower, "vid_054c") || strstr(lower, "vid&0002054c")) && !strstr(lower, "&ig_");
}

static bool device_probe(const char *path, DsDevice *dev)
{
    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE)
    {
        static bool logged = false;
        if (!logged)
            tz_log("dualsense: cannot open %s (err=%lu)", path, GetLastError());
        logged = true;
        return false;
    }

    HIDD_ATTRIBUTES attr;
    memset(&attr, 0, sizeof(attr));
    attr.Size = sizeof(attr);
    PHIDP_PREPARSED_DATA pp = NULL;
    HIDP_CAPS caps;
    memset(&caps, 0, sizeof(caps));

    if (g_api.GetAttributes(h, &attr) && attr.VendorID == DS_VID &&
        (attr.ProductID == DS_PID || attr.ProductID == DS_PID_EDGE) &&
        g_api.GetPreparsedData(h, &pp))
    {
        NTSTATUS st = g_api.GetCaps(pp, &caps);
        g_api.FreePreparsedData(pp);

        if (st == HIDP_STATUS_SUCCESS &&
            (caps.InputReportByteLength == DS_INPUT_LEN_USB ||
             caps.InputReportByteLength == DS_INPUT_LEN_BT))
        {
            memset(dev, 0, sizeof(*dev));
            dev->handle      = h;
            dev->pid         = attr.ProductID;
            dev->transport   = (caps.InputReportByteLength == DS_INPUT_LEN_BT) ? DS_TRANSPORT_BT : DS_TRANSPORT_USB;
            dev->input_len   = caps.InputReportByteLength;
            dev->output_len  = caps.OutputReportByteLength;
            dev->feature_len = caps.FeatureReportByteLength;
            return true;
        }
        static bool logged_len = false;
        if (!logged_len)
            tz_log("dualsense: ignoring %s (unexpected input report length %u)",
                   path, (unsigned)caps.InputReportByteLength);
        logged_len = true;
    }

    CloseHandle(h);
    return false;
}

static bool device_find(DsDevice *dev)
{
    GUID hid_guid;
    g_api.GetHidGuid(&hid_guid);

    HDEVINFO devs = g_api.GetClassDevsA(&hid_guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devs == INVALID_HANDLE_VALUE)
        return false;

    bool found = false;
    SP_DEVICE_INTERFACE_DATA iface;
    memset(&iface, 0, sizeof(iface));
    iface.cbSize = sizeof(iface);

    for (DWORD i = 0; !found && g_api.EnumDeviceInterfaces(devs, NULL, &hid_guid, i, &iface); i++)
    {
        union {
            SP_DEVICE_INTERFACE_DETAIL_DATA_A d;
            char bytes[1024];
        } detail;
        detail.d.cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (!g_api.GetDeviceInterfaceDetailA(devs, &iface, &detail.d, sizeof(detail), NULL, NULL))
            continue;
        if (path_is_sony(detail.d.DevicePath))
            found = device_probe(detail.d.DevicePath, dev);
    }

    g_api.DestroyDeviceInfoList(devs);
    return found;
}

static void device_read_firmware(DsDevice *dev)
{
    uint8_t buf[DS_IO_BUF_SIZE];
    memset(buf, 0, sizeof(buf));
    buf[0] = DS_FEATURE_FIRMWARE_INFO;

    ULONG len = dev->feature_len;
    if (len < DS_FEATURE_FIRMWARE_INFO_SIZE) len = DS_FEATURE_FIRMWARE_INFO_SIZE;
    if (len > sizeof(buf)) len = sizeof(buf);

    uint16_t version = 0;
    if (g_api.GetFeature(dev->handle, buf, len))
        version = (uint16_t)(buf[DS_FIRMWARE_UPDATE_VERSION_OFF] |
                             (buf[DS_FIRMWARE_UPDATE_VERSION_OFF + 1] << 8));
    else
        tz_log("dualsense: reading firmware info failed (err=%lu)", GetLastError());

    dev->vibration_v2 = ds_uses_vibration_v2(dev->pid, version);
    tz_log("dualsense: opened controller (%s, pid=%04X, firmware=%04X, reports in=%lu out=%lu)",
           dev->transport == DS_TRANSPORT_BT ? "Bluetooth" : "USB", dev->pid, version,
           dev->input_len, dev->output_len);
}

/* --- DebugInput logging --- */

static const char *stick_dir(int16_t x, int16_t y)
{
    static const char *const names[3][3] = {
        { "down-left", "down",   "down-right" },
        { "left",      "centre", "right"      },
        { "up-left",   "up",     "up-right"   }
    };
    const int t = 16000;
    int cx = (x > t) ? 2 : (x < -t) ? 0 : 1;
    int cy = (y > t) ? 2 : (y < -t) ? 0 : 1;
    return names[cy][cx];
}

static void debug_log_changes(const DsPadState *old, const DsPadState *s)
{
    static const struct { uint16_t bit; const char *name; } names[] = {
        { DS_BTN_CROSS, "Cross (A)" },       { DS_BTN_CIRCLE, "Circle (B)" },
        { DS_BTN_SQUARE, "Square (X)" },     { DS_BTN_TRIANGLE, "Triangle (Y)" },
        { DS_BTN_L1, "L1 (LB)" },            { DS_BTN_R1, "R1 (RB)" },
        { DS_BTN_L3, "L3" },                 { DS_BTN_R3, "R3" },
        { DS_BTN_BACK, "Create (Back)" },    { DS_BTN_START, "Options (Start)" },
        { DS_BTN_DPAD_UP, "D-pad up" },      { DS_BTN_DPAD_DOWN, "D-pad down" },
        { DS_BTN_DPAD_LEFT, "D-pad left" },  { DS_BTN_DPAD_RIGHT, "D-pad right" }
    };

    uint16_t changed = old->buttons ^ s->buttons;
    for (size_t i = 0; changed && i < sizeof(names) / sizeof(names[0]); i++)
    {
        if (changed & names[i].bit)
            tz_log("dualsense: %s %s", names[i].name, (s->buttons & names[i].bit) ? "down" : "up");
    }

    const int t = XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
    if ((old->lt > t) != (s->lt > t)) tz_log("dualsense: L2 (LT) %s", s->lt > t ? "down" : "up");
    if ((old->rt > t) != (s->rt > t)) tz_log("dualsense: R2 (RT) %s", s->rt > t ? "down" : "up");

    const char *l0 = stick_dir(old->lx, old->ly), *l1 = stick_dir(s->lx, s->ly);
    const char *r0 = stick_dir(old->rx, old->ry), *r1 = stick_dir(s->rx, s->ry);
    if (l0 != l1) tz_log("dualsense: left stick %s", l1);
    if (r0 != r1) tz_log("dualsense: right stick %s", r1);
}

/* --- I/O thread --- */

static void publish_state(const DsPadState *s, bool connected)
{
    AcquireSRWLockExclusive(&g_state_lock);
    if (memcmp(&g_state, s, sizeof(*s)) != 0)
        g_packet++;
    g_state = *s;
    ReleaseSRWLockExclusive(&g_state_lock);
    InterlockedExchange(&g_connected, connected ? 1 : 0);
}

static LONG wanted_motors(void)
{
    DWORD since_poll = GetTickCount() - (DWORD)InterlockedCompareExchange(&g_last_poll_tick, 0, 0);
    /* A poll landing between the two reads gives a huge value; treat it as recent */
    if (since_poll > DS_POLL_TIMEOUT_MS && since_poll < 0x80000000u)
        return 0;
    return InterlockedCompareExchange(&g_requested_motors, 0, 0);
}

/* Start an overlapped rumble write. buf must stay valid until it completes. */
static bool rumble_write_begin(DsDevice *dev, uint8_t *buf, OVERLAPPED *ol, LONG motors)
{
    uint8_t low = (uint8_t)(motors >> 8), high = (uint8_t)motors;
    DWORD len;

    memset(buf, 0, DS_IO_BUF_SIZE);
    if (dev->transport == DS_TRANSPORT_BT)
    {
        ds_build_rumble_bt(buf, low, high, dev->vibration_v2, dev->bt_seq);
        dev->bt_seq = (uint8_t)((dev->bt_seq + 1) & 0x0F);
        len = DS_OUTPUT_LEN_BT;
    }
    else
    {
        ds_build_rumble_usb(buf, low, high, dev->vibration_v2);
        len = DS_OUTPUT_LEN_USB;
    }
    /* Windows wants the longest output report's length, zero padded (as hidapi does) */
    if (len < dev->output_len && dev->output_len <= DS_IO_BUF_SIZE)
        len = dev->output_len;

    ResetEvent(ol->hEvent);
    return WriteFile(dev->handle, buf, len, NULL, ol) || GetLastError() == ERROR_IO_PENDING;
}

/* Cancel a pending request and wait until the system has let go of its buffer. */
static void cancel_and_wait(HANDLE h, OVERLAPPED *ol)
{
    DWORD n;
    CancelIoEx(h, ol);
    GetOverlappedResult(h, ol, &n, TRUE);
}

/* Serve one open controller until it disconnects or we are told to stop. */
static void device_run(DsDevice *dev, HANDLE read_event, HANDLE write_event)
{
    static uint8_t rbuf[DS_IO_BUF_SIZE], wbuf[DS_IO_BUF_SIZE];
    OVERLAPPED rol, wol;
    memset(&rol, 0, sizeof(rol));
    memset(&wol, 0, sizeof(wol));
    rol.hEvent = read_event;
    wol.hEvent = write_event;

    DsPadState prev;
    memset(&prev, 0, sizeof(prev));
    LONG sent = 0;               /* what the motors were last told */
    bool reading = false, writing = false, write_ok = true, alive = true;
    DWORD err = 0;
    int logged_id = -1;          /* report id last mentioned in the log */

    publish_state(&prev, true);

    while (alive)
    {
        if (!reading)
        {
            ResetEvent(read_event);
            if (!ReadFile(dev->handle, rbuf, dev->input_len, NULL, &rol) &&
                (err = GetLastError()) != ERROR_IO_PENDING)
                break;
            err = 0;
            reading = true;
        }

        LONG want = wanted_motors();
        if (!writing && write_ok && want != sent)
        {
            if (rumble_write_begin(dev, wbuf, &wol, want))
            {
                writing = true;
                sent = want;
                if (g_cfg.debug_input)
                    tz_log("dualsense: rumble low=%ld high=%ld", (want >> 8) & 0xFF, want & 0xFF);
            }
            else
            {
                tz_log("dualsense: rumble write failed (err=%lu), rumble disabled", GetLastError());
                write_ok = false;
            }
        }

        HANDLE waits[4] = { g_stop_event, read_event, g_rumble_event, write_event };
        DWORD r = WaitForMultipleObjects(writing ? 4 : 3, waits, FALSE,
                                         sent != 0 ? DS_POLL_TIMEOUT_MS / 2 : INFINITE);
        if (r == WAIT_OBJECT_0 || r == WAIT_FAILED)
            break;

        DWORD n = 0;
        if (WaitForSingleObject(read_event, 0) == WAIT_OBJECT_0)
        {
            reading = false;
            if (!GetOverlappedResult(dev->handle, &rol, &n, FALSE))
            {
                err = GetLastError();
                alive = false;
            }
            else
            {
                DsPadState s;
                memset(&s, 0, sizeof(s));
                bool ok = ds_parse_report(rbuf, n, dev->transport, g_cfg.touchpad_as_back, &s);
                if (n > 0 && logged_id != rbuf[0])
                {
                    logged_id = rbuf[0];
                    tz_log("dualsense: receiving report 0x%02X (%lu bytes, %s): buttons=%04X LX=%d LY=%d RX=%d RY=%d",
                           rbuf[0], n, ok ? "ok" : "not usable", s.buttons, s.lx, s.ly, s.rx, s.ry);
                }
                if (ok)
                {
                    if (g_cfg.debug_input)
                        debug_log_changes(&prev, &s);
                    prev = s;
                    publish_state(&s, true);
                }
            }
        }
        if (writing && WaitForSingleObject(write_event, 0) == WAIT_OBJECT_0)
        {
            writing = false;
            if (!GetOverlappedResult(dev->handle, &wol, &n, FALSE))
            {
                tz_log("dualsense: rumble write failed (err=%lu), rumble disabled", GetLastError());
                write_ok = false;
            }
        }
    }

    if (reading)
        cancel_and_wait(dev->handle, &rol);
    if (writing)
        cancel_and_wait(dev->handle, &wol);

    /* Leave the motors off. Fails harmlessly if the controller is gone. */
    if (sent != 0 && rumble_write_begin(dev, wbuf, &wol, 0) &&
        WaitForSingleObject(write_event, 200) != WAIT_OBJECT_0)
        cancel_and_wait(dev->handle, &wol);

    CloseHandle(dev->handle);
    InterlockedExchange(&g_requested_motors, 0);
    memset(&prev, 0, sizeof(prev));
    publish_state(&prev, false);
    tz_log("dualsense: controller closed (err=%lu)", err);
}

static DWORD WINAPI dualsense_io_thread(LPVOID param)
{
    (void)param;

    HANDLE read_event = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE write_event = CreateEventA(NULL, TRUE, FALSE, NULL);
    DWORD retry_ms = DS_RETRY_MIN_MS;
    bool logged_missing = false;

    while (read_event && write_event && WaitForSingleObject(g_stop_event, 0) != WAIT_OBJECT_0)
    {
        DsDevice dev;
        if (device_find(&dev))
        {
            device_read_firmware(&dev);
            device_run(&dev, read_event, write_event);
            retry_ms = DS_RETRY_MIN_MS;
            logged_missing = false;
        }
        else if (!logged_missing)
        {
            tz_log("dualsense: no controller found, will keep looking");
            logged_missing = true;
        }

        if (WaitForSingleObject(g_stop_event, retry_ms) == WAIT_OBJECT_0)
            break;
        retry_ms = (retry_ms * 2 > DS_RETRY_MAX_MS) ? DS_RETRY_MAX_MS : retry_ms * 2;
    }

    if (read_event) CloseHandle(read_event);
    if (write_event) CloseHandle(write_event);
    SetEvent(g_done_event);
    return 0;
}

static BOOL CALLBACK start_once(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once; (void)param; (void)ctx;
    if (!resolve_hid_apis())
    {
        tz_log("dualsense: HID APIs unavailable");
        return TRUE;
    }
    g_stop_event   = CreateEventA(NULL, TRUE, FALSE, NULL);
    g_rumble_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    g_done_event   = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (g_stop_event && g_rumble_event && g_done_event)
        g_thread = CreateThread(NULL, 0, dualsense_io_thread, NULL, 0, NULL);
    return TRUE;
}

/* --- Public API (game thread) --- */

void dualsense_init(void)
{
    /* Everything is created on first use; nothing is needed at DLL attach. */
}

void dualsense_ensure_started(void)
{
    if (g_cfg.dualsense_enabled)
        InitOnceExecuteOnce(&g_once, start_once, NULL, NULL);
}

bool dualsense_is_active(void)
{
    return g_cfg.dualsense_enabled && InterlockedCompareExchange(&g_connected, 0, 0) != 0;
}

static bool handles_slot(DWORD user_index)
{
    if (!g_cfg.dualsense_enabled || (int)user_index != g_cfg.dualsense_slot)
        return false;
    dualsense_ensure_started();
    return dualsense_is_active();
}

bool dualsense_get_state(DWORD user_index, void *p_state)
{
    if (!p_state || !handles_slot(user_index))
        return false;

    InterlockedExchange(&g_last_poll_tick, (LONG)GetTickCount());

    AcquireSRWLockShared(&g_state_lock);
    DsPadState s = g_state;
    uint32_t packet = g_packet;
    ReleaseSRWLockShared(&g_state_lock);

    XINPUT_STATE *st = (XINPUT_STATE *)p_state;
    memset(st, 0, sizeof(*st));
    st->dwPacketNumber        = packet;
    st->Gamepad.wButtons      = s.buttons;
    st->Gamepad.bLeftTrigger  = s.lt;
    st->Gamepad.bRightTrigger = s.rt;
    st->Gamepad.sThumbLX      = s.lx;
    st->Gamepad.sThumbLY      = s.ly;
    st->Gamepad.sThumbRX      = s.rx;
    st->Gamepad.sThumbRY      = s.ry;
    return true;
}

bool dualsense_set_state(DWORD user_index, const void *p_vibration)
{
    if (!p_vibration || !handles_slot(user_index))
        return false;

    const XINPUT_VIBRATION *v = (const XINPUT_VIBRATION *)p_vibration;
    LONG motors = (LONG)((v->wLeftMotorSpeed & 0xFF00) | (v->wRightMotorSpeed >> 8));
    if (InterlockedExchange(&g_requested_motors, motors) != motors)
        SetEvent(g_rumble_event);
    return true;
}

bool dualsense_get_capabilities(DWORD user_index, DWORD flags, void *p_caps)
{
    (void)flags;
    if (!p_caps || !handles_slot(user_index))
        return false;

    XINPUT_CAPABILITIES *c = (XINPUT_CAPABILITIES *)p_caps;
    memset(c, 0, sizeof(*c));
    c->Type    = XINPUT_DEVTYPE_GAMEPAD;
    c->SubType = XINPUT_DEVSUBTYPE_GAMEPAD;
    c->Flags   = XINPUT_CAPS_FFB_SUPPORTED;
    c->Gamepad.wButtons       = 0xF3FF;
    c->Gamepad.bLeftTrigger   = 0xFF;
    c->Gamepad.bRightTrigger  = 0xFF;
    c->Gamepad.sThumbLX       = -1;
    c->Gamepad.sThumbLY       = -1;
    c->Gamepad.sThumbRX       = -1;
    c->Gamepad.sThumbRY       = -1;
    c->Vibration.wLeftMotorSpeed  = 0xFFFF;
    c->Vibration.wRightMotorSpeed = 0xFFFF;
    return true;
}

void dualsense_shutdown(void)
{
    if (!g_thread)
        return;

    /* Wait for the clean-up event, not just the thread: under the loader lock a
     * thread cannot finish exiting. On process exit the thread is already dead,
     * its handle is signalled and this returns at once. */
    SetEvent(g_stop_event);
    HANDLE waits[2] = { g_done_event, g_thread };
    WaitForMultipleObjects(2, waits, FALSE, 1000);
    CloseHandle(g_thread);
    g_thread = NULL;
}
