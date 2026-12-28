/*
 * Zestiria Unlocked - PlayStation button prompts (see glyphs.h).
 */
#include "glyphs.h"
#include "active_input.h"
#include "autotest.h"
#include "config.h"
#include "memory.h"
#include "prompt_art.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define D3DX_DLL   "d3dx9_43.dll"
#define D3DX_FUNC  "D3DXCreateTextureFromFileInMemoryEx"

#define RDATA_VA   0x00cb2000u
#define RDATA_SIZE 0x001879d1u

#define TZ_D3DSPD_IUNKNOWN 0x00000001u
#define TZ_D3DFMT_A8R8G8B8 21u
#define TZ_D3DPOOL_MANAGED 1u
#define TZ_D3DX_DEFAULT    0xFFFFFFFFu

/* Textures, by the CRC32 of their files. The same in every game language. */
#define CRC_PROMPTS          0x74f5352du /* prompt atlas, 512x240 */
#define CRC_PROMPTS_PS       0x8d7a5256u /* prompt atlas of the console version, 1024x512; loaded, never drawn */
#define CRC_CONTROLS_DIAGRAM 0xa5d6e8b6u /* pad picture of the Controls screen, 2560x1440 */

typedef HRESULT (WINAPI *PFN_CreateTexFromMemEx)(
    void *dev, const void *src, UINT src_size, UINT w, UINT h, UINT mips, DWORD usage,
    DWORD format, DWORD pool, DWORD filter, DWORD mip_filter, DWORD color_key,
    void *info, void *palette, void **out_tex);
typedef ULONG   (STDMETHODCALLTYPE *PFN_Release)(void *obj);
typedef HRESULT (STDMETHODCALLTYPE *PFN_SetPrivateData)(void *res, const GUID *id, const void *data, DWORD size, DWORD flags);

static PFN_CreateTexFromMemEx g_orig_create = NULL;
static bool g_hook_done = false; /* installed, or given up */

static void com_release(void *obj)
{
    ((PFN_Release)(uintptr_t)(*(void ***)obj)[2])(obj);
}

/* --- Custom art: <dll_dir>/glyphs/<crc32>.png wins over the built-in pictures --- */

#define MAX_ART 32

typedef struct {
    uint32_t crc;
    uint32_t size;
    void    *data;
} GlyphArt;

static GlyphArt  g_art[MAX_ART];
static int       g_num_art = 0;
static INIT_ONCE g_art_once = INIT_ONCE_STATIC_INIT;

static void *read_file(const char *path, uint32_t *out_size)
{
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return NULL;

    DWORD size = GetFileSize(f, NULL), got = 0;
    void *buf = (size != INVALID_FILE_SIZE && size > 0) ? malloc(size) : NULL;
    if (buf && (!ReadFile(f, buf, size, &got, NULL) || got != size))
    {
        free(buf);
        buf = NULL;
    }
    CloseHandle(f);
    *out_size = size;
    return buf;
}

static BOOL CALLBACK load_art(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once; (void)param; (void)ctx;
    char path[MAX_PATH + 16];
    WIN32_FIND_DATAA fd;
    snprintf(path, sizeof(path), "%sglyphs\\*.png", tz_get_dll_dir());
    HANDLE h = FindFirstFileA(path, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            char *end = NULL;
            uint32_t crc = (uint32_t)strtoul(fd.cFileName, &end, 16);
            if (end != fd.cFileName + 8 || lstrcmpiA(end, ".png") != 0)
                continue;
            if (g_num_art == MAX_ART)
            {
                tz_log("glyphs: more than %d files in glyphs/, ignoring the rest", MAX_ART);
                break;
            }
            snprintf(path, sizeof(path), "%sglyphs\\%.12s", tz_get_dll_dir(), fd.cFileName);
            GlyphArt *a = &g_art[g_num_art];
            a->crc = crc;
            a->data = read_file(path, &a->size);
            if (a->data)
                g_num_art++;
            else
                tz_log("glyphs: cannot read %s", path);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    if (g_num_art)
        tz_log("glyphs: using %d custom texture(s) from %sglyphs", g_num_art, tz_get_dll_dir());
    return TRUE;
}

static const GlyphArt *find_art(uint32_t crc)
{
    for (int i = 0; i < g_num_art; i++)
        if (g_art[i].crc == crc)
            return &g_art[i];
    return NULL;
}

/* --- Built-in art, made from the game's textures as they load --- */

static ArtImage g_ps_atlas;            /* decoded, kept for good once seen */
static void    *g_prompts_dds = NULL;  /* finished prompt atlas: it is loaded with every menu */
static size_t   g_prompts_dds_size = 0;
static SRWLOCK  g_built_lock = SRWLOCK_INIT;

static void keep_ps_atlas(const void *src, size_t size)
{
    AcquireSRWLockExclusive(&g_built_lock);
    if (!g_ps_atlas.rgba && !art_decode_dds(src, size, &g_ps_atlas))
        tz_log("glyphs: cannot read the PlayStation prompt atlas");
    ReleaseSRWLockExclusive(&g_built_lock);
}

/* The PlayStation version of a texture as a DDS file, or NULL. *out_free: free() it after use. */
static const void *build_art(uint32_t crc, const void *src, size_t size, size_t *out_size, bool *out_free)
{
    const void *dds = NULL;
    ArtImage game = { 0 }, made = { 0 };
    *out_free = false;

    if (crc == CRC_PROMPTS)
    {
        AcquireSRWLockExclusive(&g_built_lock);
        if (!g_prompts_dds && g_ps_atlas.rgba && art_decode_dds(src, size, &game) &&
            art_make_prompt_atlas(&game, &g_ps_atlas, &made))
            g_prompts_dds = art_encode_dds(&made, &g_prompts_dds_size);
        dds = g_prompts_dds;
        *out_size = g_prompts_dds_size;
        ReleaseSRWLockExclusive(&g_built_lock);
    }
    else if (crc == CRC_CONTROLS_DIAGRAM && art_decode_dds(src, size, &game) && art_make_diagram(&game))
    {
        dds = art_encode_dds(&game, out_size);
        *out_free = true;
    }
    art_free(&game);
    art_free(&made);
    return dds;
}

/* --- Labels of our title menu entry (title_menu.c) --- */

static void *g_title_label[2]; /* plain, highlighted */

static void create_title_labels(void *dev)
{
    static volatile LONG once = 0;
    if (InterlockedExchange(&once, 1))
        return;
    for (int i = 0; i < 2; i++)
    {
        ArtImage im;
        size_t size = 0;
        void *dds = art_make_title_label(i == 1, &im) ? art_encode_dds(&im, &size) : NULL;
        art_free(&im);
        /* In the managed pool, so it survives a device reset */
        if (!dds || FAILED(g_orig_create(dev, dds, (UINT)size, 1280, 80, 1, 0, TZ_D3DFMT_A8R8G8B8, TZ_D3DPOOL_MANAGED,
                                         TZ_D3DX_DEFAULT, TZ_D3DX_DEFAULT, 0, NULL, NULL, &g_title_label[i])))
        {
            g_title_label[i] = NULL;
            tz_log("glyphs: cannot create the title menu label");
        }
        free(dds);
    }
}

void *glyphs_title_label(bool highlighted)
{
    return g_title_label[highlighted ? 1 : 0];
}

/* --- Original/replacement pairs ---
 *
 * Each pair is owned by the original texture: a PairGuard is attached to it as COM
 * private data, which D3D9 releases when the texture is destroyed. That removes the pair
 * before the address can be reused, and frees the replacement with its original.
 */

#define MAX_PAIRS 64

typedef struct {
    void *volatile orig;
    void *volatile ps;
} TexPair;

static TexPair       g_pairs[MAX_PAIRS];
static volatile LONG g_pairs_end = 0; /* one past the last slot ever used */
static SRWLOCK       g_pairs_lock = SRWLOCK_INIT;
static volatile bool g_want_ps = false;

typedef struct {
    void *const *vtbl;
    LONG  refs;
    int   slot;
} PairGuard;

static const GUID GUID_PairGuard =
    { 0x6d1b7c52, 0x3f0e, 0x4b7a, { 0x9a, 0x41, 0x54, 0x5a, 0x67, 0x6c, 0x79, 0x70 } };

static HRESULT STDMETHODCALLTYPE guard_query(PairGuard *g, const GUID *iid, void **out)
{
    static const GUID iid_unknown = { 0, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (memcmp(iid, &iid_unknown, sizeof(GUID)) != 0)
        return E_NOINTERFACE;
    InterlockedIncrement(&g->refs);
    *out = g;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE guard_addref(PairGuard *g)
{
    return (ULONG)InterlockedIncrement(&g->refs);
}

static ULONG STDMETHODCALLTYPE guard_release(PairGuard *g)
{
    LONG refs = InterlockedDecrement(&g->refs);
    if (refs == 0)
    {
        AcquireSRWLockExclusive(&g_pairs_lock);
        void *ps = g_pairs[g->slot].ps;
        g_pairs[g->slot].orig = NULL;
        g_pairs[g->slot].ps = NULL;
        ReleaseSRWLockExclusive(&g_pairs_lock);
        free(g);
        com_release(ps);
    }
    return (ULONG)refs;
}

static void *const GUARD_VTBL[3] = {
    (void *)(uintptr_t)guard_query, (void *)(uintptr_t)guard_addref, (void *)(uintptr_t)guard_release
};

/* Takes ownership of `ps`. Returns the slot used, or -1. */
static int add_pair(void *orig, void *ps)
{
    PairGuard *g = (PairGuard *)malloc(sizeof(*g));
    int slot = -1;
    if (g)
    {
        AcquireSRWLockExclusive(&g_pairs_lock);
        for (int i = 0; i < MAX_PAIRS && slot < 0; i++)
            if (!g_pairs[i].orig)
                slot = i;
        if (slot >= 0)
        {
            g_pairs[slot].ps = ps;
            g_pairs[slot].orig = orig;
            if (slot >= g_pairs_end)
                g_pairs_end = slot + 1;
        }
        ReleaseSRWLockExclusive(&g_pairs_lock);
    }
    if (slot < 0)
    {
        free(g);
        com_release(ps);
        return -1;
    }

    g->vtbl = GUARD_VTBL;
    g->refs = 1;
    g->slot = slot;
    PFN_SetPrivateData set_private = (PFN_SetPrivateData)(uintptr_t)(*(void ***)orig)[4];
    HRESULT hr = set_private(orig, &GUID_PairGuard, g, sizeof(void *), TZ_D3DSPD_IUNKNOWN);
    guard_release(g); /* the texture holds its own reference; on failure this undoes the pair */
    return SUCCEEDED(hr) ? slot : -1;
}

void *glyphs_map_texture(void *tex)
{
    if (!g_want_ps || !tex)
        return tex;
    for (LONG i = 0, n = g_pairs_end; i < n; i++)
    {
        if (g_pairs[i].orig == tex)
        {
            void *ps = g_pairs[i].ps;
            return ps ? ps : tex;
        }
    }
    return tex;
}

bool glyphs_playstation_wanted(void)
{
    return g_cfg.dualsense_glyphs == 2 ||
           (g_cfg.dualsense_glyphs == 0 && tz_input_active_family() == TZ_INPUT_FAMILY_PLAYSTATION);
}

void glyphs_on_present(void)
{
    bool want = glyphs_playstation_wanted();
    if (want != g_want_ps)
    {
        g_want_ps = want;
        tz_log("glyphs: showing %s prompts", want ? "PlayStation" : "Xbox");
    }
}

/* --- Texture loader hook --- */

static uint32_t crc32(const uint8_t *p, size_t len)
{
    static uint32_t table[256];
    static volatile LONG ready = 0;
    if (!ready)
    {
        /* Racing threads write the same values */
        for (uint32_t i = 0; i < 256; i++)
        {
            uint32_t c = i;
            for (int b = 0; b < 8; b++)
                c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
            table[i] = c;
        }
        InterlockedExchange(&ready, 1);
    }
    uint32_t crc = 0xFFFFFFFFu;
    while (len--)
        crc = (crc >> 8) ^ table[(crc ^ *p++) & 0xFF];
    return ~crc;
}

static bool is_pow2(uint32_t v)
{
    return (v & (v - 1)) == 0;
}

/* DumpTextures: log every texture and save the ones that can be UI art: DDS files of 16 to
 * 4096 px a side with at most 3 mip levels or a side that is not a power of two (world art
 * is a power of two with more levels). */
static void dump_texture(uint32_t crc, const uint8_t *src, uint32_t size)
{
    uint32_t hdr[32] = {0};
    if (size < sizeof(hdr))
        return;
    memcpy(hdr, src, sizeof(hdr));
    if (hdr[0] != 0x20534444u /* "DDS " */)
    {
        tz_log("dump: %08x not a DDS (magic=%08x), %u bytes", crc, hdr[0], size);
        return;
    }

    uint32_t h = hdr[3], w = hdr[4], mips = hdr[7], fourcc = hdr[21], bpp = hdr[22];
    bool save = (mips <= 3 || !is_pow2(w) || !is_pow2(h)) &&
                w >= 16 && h >= 16 && w <= 4096 && h <= 4096;
    tz_log("dump: %08x %ux%u fmt=%.4s bpp=%u mips=%u %u bytes%s",
           crc, w, h, fourcc ? (const char *)&hdr[21] : "RGB", bpp, mips, size, save ? " saved" : "");
    if (!save)
        return;

    char path[MAX_PATH + 64];
    snprintf(path, sizeof(path), "%s\\tz_dump", autotest_is_active() ? autotest_out_dir() : tz_get_dll_dir());
    CreateDirectoryA(path, NULL);
    size_t n = strlen(path);
    snprintf(path + n, sizeof(path) - n, "\\%08x_%ux%u.dds", crc, w, h);
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE)
    {
        DWORD written = 0;
        WriteFile(f, src, size, &written, NULL);
        CloseHandle(f);
    }
}

static HRESULT WINAPI hook_create_texture(
    void *dev, const void *src, UINT src_size, UINT w, UINT h, UINT mips, DWORD usage,
    DWORD format, DWORD pool, DWORD filter, DWORD mip_filter, DWORD color_key,
    void *info, void *palette, void **out_tex)
{
    HRESULT hr = g_orig_create(dev, src, src_size, w, h, mips, usage, format, pool,
                               filter, mip_filter, color_key, info, palette, out_tex);
    if (FAILED(hr) || !src || !src_size || !out_tex || !*out_tex)
        return hr;

    InitOnceExecuteOnce(&g_art_once, load_art, NULL, NULL);
    uint32_t crc = crc32((const uint8_t *)src, src_size);
    if (g_cfg.dump_textures)
        dump_texture(crc, (const uint8_t *)src, src_size);

    create_title_labels(dev);
    if (crc == CRC_PROMPTS_PS)
        keep_ps_atlas(src, src_size);

    const GlyphArt *custom = find_art(crc);
    const void *art = custom ? custom->data : NULL;
    size_t art_size = custom ? custom->size : 0;
    bool art_owned = false;
    if (!custom)
        art = build_art(crc, src, src_size, &art_size, &art_owned);
    if (art)
    {
        /* Same parameters except the format: recompressing the art to DXT5 tints it */
        void *ps = NULL;
        HRESULT ps_hr = g_orig_create(dev, art, (UINT)art_size, w, h, mips, usage, TZ_D3DFMT_A8R8G8B8, pool,
                                      filter, mip_filter, color_key, NULL, NULL, &ps);
        int slot = (SUCCEEDED(ps_hr) && ps) ? add_pair(*out_tex, ps) : -1;
        tz_log("glyphs: matched %08x (w=%d h=%d mips=%d pool=%lu) -> %s PlayStation texture %s (slot %d, hr=0x%08lx)",
               crc, (int)w, (int)h, (int)mips, pool, custom ? "custom" : "built-in",
               slot >= 0 ? "ready" : "FAILED", slot, ps_hr);
    }
    else if (crc == CRC_PROMPTS || crc == CRC_CONTROLS_DIAGRAM)
        tz_log("glyphs: %08x: no PlayStation version, it stays Xbox", crc);
    if (art_owned)
        free((void *)(uintptr_t)art);
    return hr;
}

static bool hook_inline(uint8_t *fn)
{
    static const uint8_t ms_prologue[5]   = { 0x8B, 0xFF, 0x55, 0x8B, 0xEC };
    static const uint8_t wine_prologue[7] = { 0x8D, 0x4C, 0x24, 0x04, 0x83, 0xE4, 0xF8 };
    size_t len = 0;
    const char *kind = NULL;
    if (memcmp(fn, ms_prologue, sizeof(ms_prologue)) == 0)
    {
        len = sizeof(ms_prologue);
        kind = "Microsoft";
    }
    else if (memcmp(fn, wine_prologue, sizeof(wine_prologue)) == 0)
    {
        len = sizeof(wine_prologue);
        kind = "Wine";
    }
    if (!len)
    {
        tz_log("glyphs: unknown " D3DX_FUNC " prologue %02X %02X %02X %02X %02X %02X %02X",
               fn[0], fn[1], fn[2], fn[3], fn[4], fn[5], fn[6]);
        return false;
    }
    g_orig_create = (PFN_CreateTexFromMemEx)mem_hook_trampoline(fn, len, (void *)(uintptr_t)hook_create_texture);
    if (!g_orig_create)
        return false;
    tz_log("glyphs: hooked " D3DX_FUNC " inline at %p (%s d3dx9_43)", (void *)fn, kind);
    return true;
}

/* Patch the game's own resolved import pointer(s) in .rdata */
static bool hook_import_slot(void *fn)
{
    void **slot = (void **)mem_rebase(RDATA_VA);
    int patched = 0;
    void *hook = (void *)(uintptr_t)hook_create_texture;
    g_orig_create = (PFN_CreateTexFromMemEx)(uintptr_t)fn;
    for (size_t i = 0; i < RDATA_SIZE / sizeof(void *); i++)
    {
        if (slot[i] == fn && mem_write(&slot[i], &hook, sizeof(hook), false))
        {
            tz_log("glyphs: hooked " D3DX_FUNC " through import slot %p", (void *)&slot[i]);
            patched++;
        }
    }
    return patched > 0;
}

void glyphs_init(void)
{
    HMODULE d3dx = GetModuleHandleA(D3DX_DLL);
    void *fn = d3dx ? (void *)GetProcAddress(d3dx, D3DX_FUNC) : NULL;
    if (fn)
        g_hook_done = hook_inline((uint8_t *)fn);
    else
        tz_log("glyphs: " D3DX_DLL " is not loaded yet, hooking on the first frame");
}

void glyphs_on_frame(void)
{
    if (g_hook_done)
        return;
    HMODULE d3dx = GetModuleHandleA(D3DX_DLL);
    void *fn = d3dx ? (void *)GetProcAddress(d3dx, D3DX_FUNC) : NULL;
    if (!fn)
        return;
    g_hook_done = true;
    if (!hook_inline((uint8_t *)fn) && !hook_import_slot(fn))
        tz_log("glyphs: could not hook " D3DX_FUNC "; prompts stay Xbox");
}
