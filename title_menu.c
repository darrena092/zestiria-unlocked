/*
 * Zestiria Unlocked - our entry in the title menu
 *
 * The title menu (TO12::CGameTitle, native code) is a vector of {id, texture, highlighted texture, sprite}.
 * Selecting an entry acts on its id; positions are spread evenly around a centre. Every label is a picture
 * of the same size. We add one entry after Graphics Settings with the same id, so the game opens that page,
 * and remember which of the two was selected to choose its contents.
 *
 * The entry borrows the textures and sprite of "Information", which only appears in the list behind New
 * Game. That list is never on screen together with this one, and our label is bound in place of those
 * textures only while the main list is up.
 *
 * Hook points (EAX = menu object for the first two):
 *  - 0x0065b700: build the main list
 *  - 0x0065bb30: build the list behind New Game
 *  - 0x004e9e10: open Graphics Settings from the title menu
 */
#include "title_menu.h"
#include "glyphs.h"
#include "memory.h"
#include "options_menu.h"

#include <string.h>

#define ID_GRAPHICS_SETTINGS 6

typedef struct {
    int32_t  id;
    void    *texture, *texture_on;
    void    *sprite[3]; /* reference: two bookkeeping pointers, then the sprite */
} MenuItem;

/* Offsets in the menu object */
#define MENU_INFORMATION_TEX    0x84
#define MENU_INFORMATION_TEX_ON 0x88
#define MENU_INFORMATION_SPRITE 0x118
#define MENU_ITEMS_BEGIN        0x164
#define MENU_ITEMS_END          0x168
#define MENU_SELECTED           0x174

/* Offsets in a sprite */
#define SPRITE_X 0x3c
#define SPRITE_Y 0x40

static void *g_orig_build_main = NULL;
static void *g_orig_build_sub  = NULL;
static void *g_orig_open       = NULL;

static uint8_t *g_menu = NULL;
static void *volatile g_borrowed[2]; /* the D3D textures to replace while our entry is up, or NULL */

static MenuItem *items(uint8_t *menu, int *out_count)
{
    MenuItem *begin = *(MenuItem **)(menu + MENU_ITEMS_BEGIN), *end = *(MenuItem **)(menu + MENU_ITEMS_END);
    *out_count = (int)(end - begin);
    return begin;
}

static bool readable(const void *p)
{
    MEMORY_BASIC_INFORMATION mbi;
    return (uintptr_t)p > 0x10000u && ((uintptr_t)p & 3) == 0 && VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi) &&
           mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
}

/* The IDirect3DTexture9 behind one of the game's texture handles: handle +4 -> texture object, +0x5c ->
 * graphics resource, +0. Checked against the class of a texture of ours; NULL if anything looks different. */
static void *d3d_texture(void *handle, void *ours)
{
    void **p = (void **)handle;
    static const int path[3] = { 0x04, 0x5c, 0x00 };
    for (int i = 0; i < 3; i++)
    {
        if (!readable((uint8_t *)p + path[i]))
            return NULL;
        p = *(void ***)((uint8_t *)p + path[i]);
    }
    return readable(p) && *p == *(void **)ours ? p : NULL;
}

/* The game's vector append (0x00a87d80): EAX = item, EDI = vector */
static void append_item(uint8_t *menu, const MenuItem *item)
{
    uint32_t eax = (uint32_t)(uintptr_t)item, fn = (uint32_t)mem_rebase(0x00a87d80u);
    __asm__ __volatile__("call *%[fn]"
        : "+a"(eax)
        : [fn] "S"(fn), "D"(menu + MENU_ITEMS_BEGIN)
        : "ecx", "edx", "memory", "cc");
}

static void __cdecl add_entry(uint8_t *menu)
{
    void *label = glyphs_title_label(false), *label_on = glyphs_title_label(true);
    int count, at = 0;
    MenuItem *list = items(menu, &count);
    g_menu = NULL;
    while (at < count && list[at].id != ID_GRAPHICS_SETTINGS)
        at++;
    if (!label || !label_on || at == count)
        return;

    MenuItem ours;
    ours.id = ID_GRAPHICS_SETTINGS;
    ours.texture    = *(void **)(menu + MENU_INFORMATION_TEX);
    ours.texture_on = *(void **)(menu + MENU_INFORMATION_TEX_ON);
    memcpy(ours.sprite, menu + MENU_INFORMATION_SPRITE, sizeof(ours.sprite));
    void *plain = d3d_texture(ours.texture, label), *on = d3d_texture(ours.texture_on, label);
    if (!plain || !on || !ours.sprite[2])
    {
        static bool logged = false;
        if (!logged)
            tz_log("title: WARNING - unexpected menu textures, no entry added");
        logged = true;
        return;
    }

    append_item(menu, &ours);
    list = items(menu, &count);
    memmove(&list[at + 2], &list[at + 1], (size_t)(count - at - 2) * sizeof(list[0]));
    list[at + 1] = ours;

    /* The game's layout, for one entry more */
    float x = *(float *)mem_rebase(0x00e637b4u), centre = *(float *)mem_rebase(0x00e637b8u);
    float spacing = (float)*(double *)mem_rebase(0x00d97df8u);
    for (int i = 0; i < count; i++)
    {
        uint8_t *sprite = (uint8_t *)list[i].sprite[2];
        *(float *)(sprite + SPRITE_X) = x;
        *(float *)(sprite + SPRITE_Y) = centre + spacing * (0.5f * (float)(count - 1) - (float)i);
    }
    g_borrowed[0] = plain;
    g_borrowed[1] = on;
    g_menu = menu;
}

static void __cdecl remove_entry(void)
{
    g_borrowed[0] = g_borrowed[1] = NULL;
    g_menu = NULL;
}

/* Graphics Settings is about to open: from its own entry or from ours? */
static void __cdecl choose_page(void)
{
    bool ours = false;
    if (g_menu)
    {
        int count, selected = *(int32_t *)(g_menu + MENU_SELECTED);
        MenuItem *list = items(g_menu, &count);
        ours = selected >= 0 && selected < count &&
               list[selected].texture == *(void **)(g_menu + MENU_INFORMATION_TEX);
    }
    options_menu_show_page(ours);
}

void *title_menu_map_texture(void *tex)
{
    if (!tex || !g_borrowed[0])
        return tex;
    if (tex == g_borrowed[0])
        return glyphs_title_label(false);
    if (tex == g_borrowed[1])
        return glyphs_title_label(true);
    return tex;
}

__attribute__((naked)) static void build_main_stub(void)
{
    __asm__ __volatile__(
        "pushl %%eax\n\t"
        "call *%[orig]\n\t"
        "call %P[add]\n\t" /* its argument is the EAX pushed above */
        "addl $4, %%esp\n\t"
        "ret\n\t"
        :: [orig] "m"(g_orig_build_main), [add] "i"(add_entry));
}

__attribute__((naked)) static void build_sub_stub(void)
{
    __asm__ __volatile__(
        "pushal\n\t"
        "call %P[remove]\n\t"
        "popal\n\t"
        "jmp *%[orig]\n\t"
        :: [orig] "m"(g_orig_build_sub), [remove] "i"(remove_entry));
}

__attribute__((naked)) static void open_stub(void)
{
    __asm__ __volatile__(
        "pushal\n\t"
        "call %P[choose]\n\t"
        "popal\n\t"
        "jmp *%[orig]\n\t"
        :: [orig] "m"(g_orig_open), [choose] "i"(choose_page));
}

bool title_menu_init(void)
{
    static const uint8_t build_sig[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x2C };
    static const uint8_t open_sig[6]  = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8 };
    void *build_main = (void *)mem_rebase(0x0065b700u);
    void *build_sub  = (void *)mem_rebase(0x0065bb30u);
    void *open       = (void *)mem_rebase(0x004e9e10u);
    if (memcmp(build_main, build_sig, 6) != 0 || memcmp(build_sub, build_sig, 6) != 0 ||
        memcmp(open, open_sig, 6) != 0)
    {
        tz_log("title: WARNING - menu code mismatch, no entry added");
        return false;
    }
    g_orig_open       = mem_hook_trampoline(open, 6, (void *)(uintptr_t)open_stub);
    g_orig_build_sub  = mem_hook_trampoline(build_sub, 6, (void *)(uintptr_t)build_sub_stub);
    g_orig_build_main = mem_hook_trampoline(build_main, 6, (void *)(uintptr_t)build_main_stub);
    tz_log("title: added a menu entry (0x0065B700)");
    return true;
}
