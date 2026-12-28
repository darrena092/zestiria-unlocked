/*
 * Tales of Zestiria Unified Patch - Visual & QoL Enhancements
 *
 * Verified binary targets:
 *  - Shadow map resolution (0x00a622f3):
 *      low=512 (0x00a622fd), med=1024 (0x00a6230f), high=2048 (0x00a62321), default [0x00e57078]
 *  - Draw distance multipliers (0x005066a0 & 0x005835ea):
 *      Redirects the specific `fld dword [imm32]` operands at 0x005066b3, 0x005066bc,
 *      and 0x00583603 to our own private floats (NEVER mutating shared .rdata 2.0f/3.0f!).
 *  - SplashScreen thread (0x00533570, DWORD WINAPI(LPVOID), ret 4):
 *      returns 0 immediately when SkipSplash=1
 */
#include "enhancements.h"
#include "config.h"
#include "memory.h"

#include <string.h>

/* Private float constants pointed to by redirected draw-distance instructions */
static float g_draw_dist_med = 2.0f;
static float g_draw_dist_far = 3.0f;
static float g_far_clip_far  = 20000.0f;

static uint32_t clamp_shadow_dim(uint32_t dim)
{
    if (dim > 4096u)
        return 4096u;
    if (dim < 256u)
        return 256u;
    return dim;
}

static void patch_shadow_resolution(void)
{
    if (g_cfg.shadow_scale <= 1)
        return;

    static const uint8_t sig_shadow[] = {
        0xA1, 0x00, 0x00, 0x00, 0x00,
        0x83, 0xF8, 0x01,
        0x75, 0x0D,
        0xBF, 0x00, 0x02, 0x00, 0x00
    };
    static const char mask_shadow[] = "x????xxxxxxxxxx";

    uint8_t *addr = (uint8_t *)mem_scan(sig_shadow, mask_shadow, sizeof(sig_shadow));
    if (!addr)
    {
        tz_log("enhancements: WARNING - shadow resolution table signature not found");
        return;
    }

    uint32_t low_imm = 0, med_imm = 0, high_imm = 0;
    memcpy(&low_imm,  addr + 0x0B, 4);
    memcpy(&med_imm,  addr + 0x1D, 4);
    memcpy(&high_imm, addr + 0x2F, 4);

    if (low_imm != 512u || med_imm != 1024u || high_imm != 2048u)
    {
        tz_log("enhancements: WARNING - unexpected shadow dims (%u/%u/%u), skipping",
               low_imm, med_imm, high_imm);
        return;
    }

    uint32_t new_low  = clamp_shadow_dim(low_imm  * (uint32_t)g_cfg.shadow_scale);
    uint32_t new_med  = clamp_shadow_dim(med_imm  * (uint32_t)g_cfg.shadow_scale);
    uint32_t new_high = clamp_shadow_dim(high_imm * (uint32_t)g_cfg.shadow_scale);

    mem_write(addr + 0x0B, &new_low,  4, true);
    mem_write(addr + 0x1D, &new_med,  4, true);
    mem_write(addr + 0x2F, &new_high, 4, true);

    uint32_t shadow_global_va = 0;
    memcpy(&shadow_global_va, addr + 0x11, 4);
    if (shadow_global_va)
        mem_write((void *)(uintptr_t)shadow_global_va, &new_high, 4, false);

    tz_log("enhancements: shadow resolution scaled %dx -> %u / %u / %u",
           g_cfg.shadow_scale, new_low, new_med, new_high);
}

static void patch_draw_distance(void)
{
    if (g_cfg.draw_distance_mult <= 1.01f && g_cfg.draw_distance_mult >= 0.99f)
        return;

    /* 1. 0x005066a0 draw-distance multiplier lookup:
     *   0x005066ab: A1 ?? ?? ?? ??   mov eax, [0x00e63f78]
     *   0x005066b0: D9 5D F0         fstp dword [ebp - 0x10]
     *   0x005066b3: D9 05 ?? ?? ?? ?? fld dword [0x00d51b64] (med = 2.0f)
     *   0x005066b9: D9 5D F4         fstp dword [ebp - 0x0c]
     *   0x005066bc: D9 05 ?? ?? ?? ?? fld dword [0x00d51b60] (far = 3.0f)
     *   0x005066c2: D9 5D F8         fstp dword [ebp - 0x08]
     *   0x005066c5: D9 44 85 F0      fld dword [ebp + eax*4 - 0x10]
     */
    static const uint8_t sig_dd_mult[] = {
        0xA1, 0x00, 0x00, 0x00, 0x00,
        0xD9, 0x5D, 0xF0,
        0xD9, 0x05, 0x00, 0x00, 0x00, 0x00,
        0xD9, 0x5D, 0xF4,
        0xD9, 0x05, 0x00, 0x00, 0x00, 0x00,
        0xD9, 0x5D, 0xF8,
        0xD9, 0x44, 0x85, 0xF0
    };
    static const char mask_dd_mult[] = "x????xxxxx????xxxxx????xxxxxxx";

    uint8_t *dd_addr = (uint8_t *)mem_scan(sig_dd_mult, mask_dd_mult, sizeof(sig_dd_mult));
    if (dd_addr)
    {
        g_draw_dist_med = 2.0f * g_cfg.draw_distance_mult;
        g_draw_dist_far = 3.0f * g_cfg.draw_distance_mult;

        uint32_t p_med = (uint32_t)(uintptr_t)&g_draw_dist_med;
        uint32_t p_far = (uint32_t)(uintptr_t)&g_draw_dist_far;

        mem_write(dd_addr + 0x0A, &p_med, 4, true);
        mem_write(dd_addr + 0x13, &p_far, 4, true);

        tz_log("enhancements: redirected draw distance multipliers at %p -> med=%.2f, far=%.2f",
               (void *)dd_addr, g_draw_dist_med, g_draw_dist_far);
    }

    /* 2. 0x005835ea far-clip plane table:
     *   0x005835ea: A1 ?? ?? ?? ??        mov eax, [0x00e63f78]
     *   0x005835ef: D9 9C 24 B8 02 00 00  fstp dword [esp + 0x2b8]
     *   0x005835f6: D9 05 ?? ?? ?? ??     fld dword [0x00d5648c] (10000.0f)
     *   0x005835fc: D9 9C 24 BC 02 00 00  fstp dword [esp + 0x2bc]
     *   0x00583603: D9 05 ?? ?? ?? ??     fld dword [0x00d5705c] (20000.0f)
     */
    static const uint8_t sig_far_clip[] = {
        0xA1, 0x00, 0x00, 0x00, 0x00,
        0xD9, 0x9C, 0x24, 0xB8, 0x02, 0x00, 0x00,
        0xD9, 0x05, 0x00, 0x00, 0x00, 0x00,
        0xD9, 0x9C, 0x24, 0xBC, 0x02, 0x00, 0x00,
        0xD9, 0x05
    };
    static const char mask_far_clip[] = "x????xxxxxxxxx????xxxxxxxxx";

    uint8_t *fc_addr = (uint8_t *)mem_scan(sig_far_clip, mask_far_clip, sizeof(sig_far_clip));
    if (fc_addr)
    {
        g_far_clip_far = 20000.0f * g_cfg.draw_distance_mult;
        if (g_far_clip_far > 100000.0f)
            g_far_clip_far = 100000.0f;

        uint32_t p_clip = (uint32_t)(uintptr_t)&g_far_clip_far;
        mem_write(fc_addr + 0x1B, &p_clip, 4, true);

        tz_log("enhancements: redirected far clip plane at %p -> %.1f",
               (void *)fc_addr, g_far_clip_far);
    }
}

static void patch_skip_splash(void)
{
    if (!g_cfg.skip_splash)
        return;

    static const uint8_t sig_splash[] = {
        0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC,
        0x5C, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x53, 0x56,
        0x57, 0x33, 0xDB, 0x68, 0x00, 0x7F, 0x00, 0x00
    };
    static const char mask_splash[] = "xxxxxxxxxx????xxxxxxxxxx";

    void *splash_addr = mem_scan(sig_splash, mask_splash, sizeof(sig_splash));
    if (splash_addr)
    {
        static const uint8_t ret0_stdcall4[5] = { 0x33, 0xC0, 0xC2, 0x04, 0x00 };
        mem_write(splash_addr, ret0_stdcall4, sizeof(ret0_stdcall4), true);
        tz_log("enhancements: disabled SplashScreen at %p", splash_addr);
    }
}

void enhancements_init(void)
{
    patch_shadow_resolution();
    patch_draw_distance();
    patch_skip_splash();
}
