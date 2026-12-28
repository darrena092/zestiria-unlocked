#include "common.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>

static CRITICAL_SECTION g_log_cs;
static bool g_log_cs_init = false;
static HANDLE g_log_file = INVALID_HANDLE_VALUE;
static char g_dll_dir[MAX_PATH] = {0};

static void init_dll_dir(HMODULE self_module)
{
    char full_path[MAX_PATH];
    DWORD len = GetModuleFileNameA(self_module, full_path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
    {
        g_dll_dir[0] = '\0';
        return;
    }
    char *slash = strrchr(full_path, '\\');
    if (slash)
    {
        size_t dir_len = (size_t)(slash - full_path) + 1;
        if (dir_len < MAX_PATH)
        {
            memcpy(g_dll_dir, full_path, dir_len);
            g_dll_dir[dir_len] = '\0';
        }
    }
}

const char *tz_get_dll_dir(void)
{
    return g_dll_dir;
}

void tz_log_init(HMODULE self_module, bool enable_file)
{
    init_dll_dir(self_module);

    if (!g_log_cs_init)
    {
        InitializeCriticalSection(&g_log_cs);
        g_log_cs_init = true;
    }

    if (!enable_file)
        return;

    char log_path[MAX_PATH];
    snprintf(log_path, sizeof(log_path), "%stz_patch.log", g_dll_dir);
    g_log_file = CreateFileA(
        log_path,
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        NULL
    );
}

void tz_log_shutdown(void)
{
    if (g_log_cs_init)
        EnterCriticalSection(&g_log_cs);

    if (g_log_file != INVALID_HANDLE_VALUE)
    {
        CloseHandle(g_log_file);
        g_log_file = INVALID_HANDLE_VALUE;
    }

    if (g_log_cs_init)
    {
        LeaveCriticalSection(&g_log_cs);
        DeleteCriticalSection(&g_log_cs);
        g_log_cs_init = false;
    }
}

void tz_log(const char *fmt, ...)
{
    if (!g_log_cs_init || g_log_file == INVALID_HANDLE_VALUE)
        return;

    char buf[1024];
    SYSTEMTIME st;
    GetLocalTime(&st);
    int prefix = snprintf(
        buf, sizeof(buf),
        "[%02u:%02u:%02u.%03u] ",
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds
    );
    if (prefix < 0)
        prefix = 0;

    va_list ap;
    va_start(ap, fmt);
    int body = vsnprintf(buf + prefix, sizeof(buf) - (size_t)prefix - 2, fmt, ap);
    va_end(ap);

    if (body < 0)
        body = 0;

    size_t total = (size_t)prefix + (size_t)body;
    if (total > sizeof(buf) - 3)
        total = sizeof(buf) - 3;

    buf[total++] = '\r';
    buf[total++] = '\n';

    EnterCriticalSection(&g_log_cs);
    if (g_log_file != INVALID_HANDLE_VALUE)
    {
        DWORD written = 0;
        WriteFile(g_log_file, buf, (DWORD)total, &written, NULL);
    }
    LeaveCriticalSection(&g_log_cs);
}

void tz_get_desktop_mode(int *out_w, int *out_h, int *out_hz)
{
    DEVMODEA dm;
    memset(&dm, 0, sizeof(dm));
    dm.dmSize = sizeof(dm);

    int w = 1920, h = 1080, hz = 60;
    if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &dm))
    {
        if (dm.dmPelsWidth > 0 && dm.dmPelsHeight > 0)
        {
            w = (int)dm.dmPelsWidth;
            h = (int)dm.dmPelsHeight;
        }
        if (dm.dmDisplayFrequency > 1)
        {
            hz = (int)dm.dmDisplayFrequency;
        }
    }
    else
    {
        int sx = GetSystemMetrics(SM_CXSCREEN);
        int sy = GetSystemMetrics(SM_CYSCREEN);
        if (sx > 0 && sy > 0)
        {
            w = sx;
            h = sy;
        }
    }

    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    if (out_hz) *out_hz = hz;
}

static PVOID g_veh_handle = NULL;

static LONG CALLBACK tz_crash_veh(PEXCEPTION_POINTERS ep)
{
    if (!ep || !ep->ExceptionRecord)
        return EXCEPTION_CONTINUE_SEARCH;

    DWORD code = ep->ExceptionRecord->ExceptionCode;
    /* Ignore benign C++ / MSVC thread-naming / debugger exceptions */
    if (code == 0xE06D7363u || code == 0x406D1388u || code == 0x40010006u || code == 0x80000003u)
        return EXCEPTION_CONTINUE_SEARCH;

    /* Log fatal hardware/access/div0 exceptions */
    if (code == EXCEPTION_ACCESS_VIOLATION ||
        code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
        code == EXCEPTION_INT_OVERFLOW ||
        code == EXCEPTION_ILLEGAL_INSTRUCTION ||
        code == EXCEPTION_STACK_OVERFLOW ||
        code == EXCEPTION_PRIV_INSTRUCTION)
    {
        void *addr = ep->ExceptionRecord->ExceptionAddress;
        HMODULE hmod = NULL;
        char mod_name[MAX_PATH] = "<unknown>";
        uintptr_t mod_off = 0;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)addr, &hmod) && hmod)
        {
            GetModuleFileNameA(hmod, mod_name, sizeof(mod_name));
            mod_off = (uintptr_t)addr - (uintptr_t)hmod;
        }
        CONTEXT *c = ep->ContextRecord;
        tz_log("CRASH: code=0x%08lX eip=%p (%s + 0x%X) eax=0x%08lX ebx=0x%08lX ecx=0x%08lX edx=0x%08lX esi=0x%08lX edi=0x%08lX esp=0x%08lX ebp=0x%08lX tid=%lu",
               code, addr, mod_name, (unsigned)mod_off,
               c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Esp, c->Ebp,
               GetCurrentThreadId());
        if (g_log_file != INVALID_HANDLE_VALUE)
            FlushFileBuffers(g_log_file);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void tz_install_crash_handler(void)
{
    if (!g_veh_handle)
        g_veh_handle = AddVectoredExceptionHandler(1, tz_crash_veh);
}
