#include "sdl_bridge.h"
#include "dualsense.h"
#include "memory.h"

#include <string.h>

typedef HMODULE (WINAPI *PFN_LoadLibraryW)(LPCWSTR);
typedef void *(__cdecl *PFN_SDL_JoystickOpen)(int index);
/* Really `SDL_JoystickGUID f(int)`: a 16-byte struct returned through a hidden first
 * argument that the caller removes, as both MSVC and this SDL2.dll do it. */
typedef void *(__cdecl *PFN_SDL_JoystickGetDeviceGUID)(uint8_t guid[16], int index);

static HMODULE g_self = NULL;
static PFN_LoadLibraryW              g_orig_load_library = NULL;
static PFN_SDL_JoystickOpen          g_orig_joystick_open = NULL;
static PFN_SDL_JoystickGetDeviceGUID g_joystick_guid = NULL;

bool sdl_hook_dynapi(void *export_addr, void *hook_fn, void **out_orig)
{
    uint8_t *p = (uint8_t *)export_addr;
    if (!p || p[0] != 0xA1 || p[5] != 0xFF || p[6] != 0xE0)
        return false;

    uint32_t slot_va = 0;
    memcpy(&slot_va, p + 1, 4);
    void **slot = (void **)(uintptr_t)slot_va;
    if (!slot || !*slot)
        return false;

    *out_orig = *slot;
    return mem_write(slot, &hook_fn, sizeof(void *), false);
}

/*
 * SDL also lists the DualSense as a plain DirectInput joystick with no known button
 * layout, and the game would read that alongside the pad we present. The game opens
 * such devices with SDL_JoystickOpen (mapped ones go through SDL_GameControllerOpen)
 * and skips an index that fails to open, so refuse it while we handle the controller.
 */
static void * __cdecl hook_joystick_open(int index)
{
    if (g_joystick_guid && dualsense_is_active())
    {
        /* SDL 2.0.3 uses DirectInput's guidProduct: vendor id, product id, ... */
        uint8_t g[16] = {0};
        g_joystick_guid(g, index);
        unsigned vid = g[0] | ((unsigned)g[1] << 8), pid = g[2] | ((unsigned)g[3] << 8);
        if (vid == 0x054C && (pid == 0x0CE6 || pid == 0x0DF2))
        {
            tz_log("sdl: hiding DirectInput copy of the DualSense (joystick %d)", index);
            return NULL;
        }
    }
    return g_orig_joystick_open(index);
}

static HMODULE WINAPI hook_load_library_w(LPCWSTR name)
{
    if (name && lstrcmpiW(name, L"XInput1_4.dll") == 0)
    {
        /* Take a reference, as SDL calls FreeLibrary on this later */
        HMODULE self = NULL;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)(void *)g_self, &self))
        {
            bool hooked = g_orig_joystick_open != NULL;
            HMODULE sdl = GetModuleHandleA("SDL2.dll");
            if (!hooked && sdl)
            {
                g_joystick_guid = (PFN_SDL_JoystickGetDeviceGUID)(void *)GetProcAddress(sdl, "SDL_JoystickGetDeviceGUID");
                hooked = sdl_hook_dynapi((void *)GetProcAddress(sdl, "SDL_JoystickOpen"),
                                         (void *)(uintptr_t)hook_joystick_open, (void **)&g_orig_joystick_open);
            }
            tz_log("sdl: XInput1_4.dll load redirected to this DLL (JoystickOpen hook=%d)", (int)hooked);
            return self;
        }
    }
    return g_orig_load_library(name);
}

void sdl_bridge_init(HMODULE self_module)
{
    g_self = self_module;

    uint8_t *base = (uint8_t *)GetModuleHandleA("SDL2.dll");
    if (!base)
    {
        tz_log("sdl: SDL2.dll is not loaded; controller input is not routed through the patch");
        return;
    }

    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (rva)
    {
        const IMAGE_IMPORT_DESCRIPTOR *imp = (const IMAGE_IMPORT_DESCRIPTOR *)(base + rva);
        for (; imp->Name; imp++)
        {
            if (!imp->OriginalFirstThunk)
                continue;
            const IMAGE_THUNK_DATA *names = (const IMAGE_THUNK_DATA *)(base + imp->OriginalFirstThunk);
            IMAGE_THUNK_DATA *slots = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
            for (; names->u1.AddressOfData; names++, slots++)
            {
                if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
                    continue;
                const IMAGE_IMPORT_BY_NAME *n = (const IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData);
                if (strcmp((const char *)n->Name, "LoadLibraryW") != 0)
                    continue;

                g_orig_load_library = (PFN_LoadLibraryW)(uintptr_t)slots->u1.Function;
                void *hook = (void *)(uintptr_t)hook_load_library_w;
                bool ok = mem_write(&slots->u1.Function, &hook, sizeof(hook), false);
                tz_log("sdl: hooked SDL2's LoadLibraryW import (%s)", ok ? "ok" : "FAILED");
                return;
            }
        }
    }
    tz_log("sdl: SDL2.dll has no LoadLibraryW import; controller input is not routed through the patch");
}
