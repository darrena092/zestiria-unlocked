#include "memory.h"

#include <psapi.h>
#include <string.h>

#define DEFAULT_IMAGE_BASE 0x00400000u

static uintptr_t g_image_base = 0;
static size_t    g_image_size = 0;

bool mem_init(void)
{
    HMODULE hmod = GetModuleHandleA(NULL);
    if (!hmod)
        return false;

    MODULEINFO mi;
    memset(&mi, 0, sizeof(mi));
    if (GetModuleInformation(GetCurrentProcess(), hmod, &mi, sizeof(mi)) &&
        mi.lpBaseOfDll && mi.SizeOfImage)
    {
        g_image_base = (uintptr_t)mi.lpBaseOfDll;
        g_image_size = (size_t)mi.SizeOfImage;
        return true;
    }

    /* Fallback: read SizeOfImage from PE header */
    g_image_base = (uintptr_t)hmod;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)hmod;
    if (dos->e_magic == IMAGE_DOS_SIGNATURE)
    {
        IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((uint8_t *)hmod + dos->e_lfanew);
        if (nt->Signature == IMAGE_NT_SIGNATURE)
        {
            g_image_size = (size_t)nt->OptionalHeader.SizeOfImage;
            return true;
        }
    }
    return false;
}

uintptr_t mem_image_base(void)
{
    return g_image_base;
}

size_t mem_image_size(void)
{
    return g_image_size;
}

uintptr_t mem_rebase(uint32_t link_addr)
{
    return g_image_base + ((uintptr_t)link_addr - (uintptr_t)DEFAULT_IMAGE_BASE);
}

static bool is_readable_protect(DWORD prot)
{
    if (prot & (PAGE_GUARD | PAGE_NOACCESS))
        return false;
    DWORD base = prot & 0xFF;
    return base == PAGE_READONLY ||
           base == PAGE_READWRITE ||
           base == PAGE_WRITECOPY ||
           base == PAGE_EXECUTE_READ ||
           base == PAGE_EXECUTE_READWRITE ||
           base == PAGE_EXECUTE_WRITECOPY;
}

void *mem_scan_range(uintptr_t start, size_t size, const uint8_t *pattern, const char *mask, size_t len)
{
    if (!start || !size || !pattern || !mask || len == 0 || len > size)
        return NULL;

    uintptr_t cur = start;
    uintptr_t limit = start + size;

    while (cur < limit)
    {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery((LPCVOID)cur, &mbi, sizeof(mbi)) == 0)
            break;

        uintptr_t region_end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        if (region_end <= cur)
            break;

        uintptr_t scan_end = (region_end < limit) ? region_end : limit;

        if (mbi.State == MEM_COMMIT && is_readable_protect(mbi.Protect))
        {
            const uint8_t *p = (const uint8_t *)cur;
            size_t avail = (size_t)(scan_end - cur);
            if (avail >= len)
            {
                size_t max_i = avail - len;
                for (size_t i = 0; i <= max_i; i++)
                {
                    bool matched = true;
                    for (size_t j = 0; j < len; j++)
                    {
                        if (mask[j] == 'x' && p[i + j] != pattern[j])
                        {
                            matched = false;
                            break;
                        }
                    }
                    if (matched)
                        return (void *)(p + i);
                }
            }
        }

        cur = region_end;
    }

    return NULL;
}

void *mem_scan(const uint8_t *pattern, const char *mask, size_t len)
{
    return mem_scan_range(g_image_base, g_image_size, pattern, mask, len);
}

bool mem_write(void *dst, const void *src, size_t len, bool is_code)
{
    if (!dst || !src || len == 0)
        return false;

    DWORD old_prot = 0;
    DWORD new_prot = is_code ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
    if (!VirtualProtect(dst, len, new_prot, &old_prot))
        return false;

    memcpy(dst, src, len);

    DWORD dummy_prot = 0;
    VirtualProtect(dst, len, old_prot, &dummy_prot);

    if (is_code)
        FlushInstructionCache(GetCurrentProcess(), dst, len);

    return true;
}

bool mem_make_writable(void *addr, size_t len)
{
    if (!addr || len == 0)
        return false;
    DWORD old_prot = 0;
    return VirtualProtect(addr, len, PAGE_READWRITE, &old_prot) != 0;
}

bool mem_install_jmp(void *src, void *dst, size_t patch_len)
{
    if (!src || !dst || patch_len < 5 || patch_len > 32)
        return false;

    uint8_t buf[32];
    memset(buf, 0x90, patch_len);
    buf[0] = 0xE9;
    int32_t rel = (int32_t)((uintptr_t)dst - ((uintptr_t)src + 5));
    memcpy(buf + 1, &rel, 4);

    return mem_write(src, buf, patch_len, true);
}

bool mem_install_call(void *src, void *dst, size_t patch_len)
{
    if (!src || !dst || patch_len < 5 || patch_len > 32)
        return false;

    uint8_t buf[32];
    memset(buf, 0x90, patch_len);
    buf[0] = 0xE8;
    int32_t rel = (int32_t)((uintptr_t)dst - ((uintptr_t)src + 5));
    memcpy(buf + 1, &rel, 4);

    return mem_write(src, buf, patch_len, true);
}

void *mem_hook_trampoline(void *src, size_t stolen_len, void *hook)
{
    if (!src || !hook || stolen_len < 5 || stolen_len > 32)
        return NULL;

    uint8_t *tramp = (uint8_t *)VirtualAlloc(
        NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE
    );
    if (!tramp)
        return NULL;

    memcpy(tramp, src, stolen_len);

    /* If the first stolen instruction is a 5-byte relative CALL/JMP, relocate it */
    if (tramp[0] == 0xE8 || tramp[0] == 0xE9)
    {
        int32_t orig_rel = 0;
        memcpy(&orig_rel, (const uint8_t *)src + 1, 4);
        uintptr_t target = (uintptr_t)src + 5 + orig_rel;
        int32_t new_rel = (int32_t)(target - ((uintptr_t)tramp + 5));
        memcpy(tramp + 1, &new_rel, 4);
    }

    /* Append JMP back to src + stolen_len */
    tramp[stolen_len] = 0xE9;
    int32_t back_rel = (int32_t)(((uintptr_t)src + stolen_len) - ((uintptr_t)tramp + stolen_len + 5));
    memcpy(tramp + stolen_len + 1, &back_rel, 4);

    FlushInstructionCache(GetCurrentProcess(), tramp, 64);

    if (!mem_install_jmp(src, hook, stolen_len))
    {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return NULL;
    }

    return tramp;
}
