/* Native unit tests (host gcc): `make test` */
#include "../dualsense_parse.h"
#include "../steam_pad_info.h"

#include <stdio.h>
#include <string.h>

static int g_checks = 0, g_fails = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

/* Independent CRC-32: table driven, over one contiguous buffer with the seed
 * byte prepended (the implementation is bitwise and folds the seed in). */
static uint32_t ref_crc32(uint8_t seed, const uint8_t *data, size_t len)
{
    uint32_t table[256];
    for (uint32_t n = 0; n < 256; n++)
    {
        uint32_t c = n;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        table[n] = c;
    }
    uint8_t all[128];
    all[0] = seed;
    memcpy(all + 1, data, len);
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len + 1; i++)
        crc = table[(crc ^ all[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

static void put_crc(uint8_t *r, uint8_t seed)
{
    uint32_t crc = ref_crc32(seed, r, 74);
    for (int i = 0; i < 4; i++)
        r[74 + i] = (uint8_t)(crc >> (8 * i));
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* The three input layouts: where the sticks, triggers and buttons sit */
typedef struct {
    const char *name;
    DsTransport transport;
    uint8_t id;
    size_t len;
    int sticks, triggers, buttons;
} Layout;

static const Layout LAYOUTS[] = {
    { "usb 0x01",          DS_TRANSPORT_USB, 0x01, 64, 1, 5, 8 },
    { "bt 0x31",           DS_TRANSPORT_BT,  0x31, 78, 2, 6, 9 },
    { "bt 0x01 (10)",      DS_TRANSPORT_BT,  0x01, 10, 1, 8, 5 },
    { "bt 0x01 (padded)",  DS_TRANSPORT_BT,  0x01, 78, 1, 8, 5 },
};

static void make_idle(const Layout *l, uint8_t *r)
{
    memset(r, 0, 78);
    r[0] = l->id;
    for (int i = 0; i < 4; i++)
        r[l->sticks + i] = 0x80;
    r[l->buttons] = 0x08;
}

static bool parse(const Layout *l, uint8_t *r, bool touch, DsPadState *s)
{
    if (l->id == 0x31)
        put_crc(r, 0xA1);
    memset(s, 0xEE, sizeof(*s));
    return ds_parse_report(r, l->len, l->transport, touch, s);
}

static void test_captured_idle(void)
{
    /* Read from a real DualSense over USB, nobody touching it */
    static const uint8_t cap[64] = {
        0x01, 0x80, 0x7b, 0x80, 0x7f, 0x00, 0x00, 0x82, 0x08, 0x00, 0x00, 0x00, 0x21, 0x11, 0x72, 0x50,
        0x0a, 0x00, 0xee, 0xff, 0xff, 0xff, 0x53, 0x00, 0xac, 0x1f, 0x15, 0x05, 0x2d, 0xfc, 0x9b, 0xea,
        0x0e, 0x80, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x09, 0x09, 0x00, 0x00, 0x00, 0x00,
        0x00, 0xae, 0x0e, 0x9c, 0xea, 0x28, 0x08, 0x00, 0xdb, 0xa9, 0x91, 0x33, 0x37, 0xd9, 0x66, 0x39
    };
    DsPadState s;
    CHECK(ds_parse_report(cap, sizeof(cap), DS_TRANSPORT_USB, true, &s));
    CHECK(s.buttons == 0);
    CHECK(s.lt == 0 && s.rt == 0);
    CHECK(s.lx > -2000 && s.lx < 2000);
    CHECK(s.ly > -2000 && s.ly < 2000);
    CHECK(s.rx > -2000 && s.rx < 2000);
    CHECK(s.ry > -2000 && s.ry < 2000);
}

static void test_layout(const Layout *l)
{
    uint8_t r[78];
    DsPadState s;
    int before = g_fails;

    make_idle(l, r);
    CHECK(parse(l, r, true, &s));
    CHECK(s.buttons == 0 && s.lt == 0 && s.rt == 0);

    static const struct { int byte; uint8_t bit; uint16_t want; } BTN[] = {
        { 0, 0x10, 0x4000 }, /* Square = X */
        { 0, 0x20, 0x1000 }, /* Cross = A */
        { 0, 0x40, 0x2000 }, /* Circle = B */
        { 0, 0x80, 0x8000 }, /* Triangle = Y */
        { 1, 0x01, 0x0100 }, /* L1 */
        { 1, 0x02, 0x0200 }, /* R1 */
        { 1, 0x10, 0x0020 }, /* Create = Back */
        { 1, 0x20, 0x0010 }, /* Options = Start */
        { 1, 0x40, 0x0040 }, /* L3 */
        { 1, 0x80, 0x0080 }, /* R3 */
        { 2, 0x01, 0x0000 }, /* PS: not mapped */
    };
    for (size_t i = 0; i < sizeof(BTN) / sizeof(BTN[0]); i++)
    {
        make_idle(l, r);
        r[l->buttons + BTN[i].byte] |= BTN[i].bit;
        CHECK(parse(l, r, false, &s));
        CHECK(s.buttons == BTN[i].want);
    }

    /* Touchpad click only when enabled */
    make_idle(l, r);
    r[l->buttons + 2] = 0x02;
    CHECK(parse(l, r, false, &s) && s.buttons == 0);
    CHECK(parse(l, r, true, &s) && s.buttons == 0x0020);

    /* Hat, clockwise from up; 8 and above are neutral */
    static const uint16_t HAT[8] = { 0x1, 0x9, 0x8, 0xA, 0x2, 0x6, 0x4, 0x5 };
    for (uint8_t h = 0; h < 16; h++)
    {
        make_idle(l, r);
        r[l->buttons] = h;
        CHECK(parse(l, r, false, &s));
        CHECK(s.buttons == (h < 8 ? HAT[h] : 0));
    }

    /* Stick extremes on each axis separately; up is positive */
    make_idle(l, r);
    r[l->sticks + 0] = 0x00; r[l->sticks + 1] = 0x00;
    r[l->sticks + 2] = 0xFF; r[l->sticks + 3] = 0xFF;
    CHECK(parse(l, r, false, &s));
    CHECK(s.lx == -32768 && s.ly == 32767 && s.rx == 32767 && s.ry == -32768);
    r[l->sticks + 0] = 0xFF; r[l->sticks + 1] = 0xFF;
    r[l->sticks + 2] = 0x00; r[l->sticks + 3] = 0x00;
    CHECK(parse(l, r, false, &s));
    CHECK(s.lx == 32767 && s.ly == -32768 && s.rx == -32768 && s.ry == 32767);

    make_idle(l, r);
    r[l->triggers] = 0x40; r[l->triggers + 1] = 0xFF;
    CHECK(parse(l, r, false, &s));
    CHECK(s.lt == 0x40 && s.rt == 0xFF && s.buttons == 0);

    printf("  %-18s %s\n", l->name, g_fails == before ? "ok" : "FAILED");
}

static void test_rejects(void)
{
    uint8_t r[78];
    DsPadState s;
    make_idle(&LAYOUTS[1], r);
    put_crc(r, 0xA1);
    r[9] ^= 0x20; /* corrupt after the CRC was computed */
    CHECK(!ds_parse_report(r, 78, DS_TRANSPORT_BT, false, &s));
    r[9] ^= 0x20;
    CHECK(ds_parse_report(r, 78, DS_TRANSPORT_BT, false, &s));
    CHECK(!ds_parse_report(r, 77, DS_TRANSPORT_BT, false, &s));
    CHECK(!ds_parse_report(r, 78, DS_TRANSPORT_USB, false, &s));
    make_idle(&LAYOUTS[0], r);
    CHECK(!ds_parse_report(r, 10, DS_TRANSPORT_USB, false, &s));
    CHECK(!ds_parse_report(r, 0, DS_TRANSPORT_USB, false, &s));
}

static void test_output(void)
{
    /* Standard CRC-32 check value: "123456789" -> CBF43926 */
    CHECK(ref_crc32('1', (const uint8_t *)"23456789", 8) == 0xCBF43926u);
    CHECK(ds_bt_crc32('1', (const uint8_t *)"23456789", 8) == 0xCBF43926u);

    uint8_t u[DS_OUTPUT_LEN_USB];
    ds_build_rumble_usb(u, 0xAA, 0x55, false);
    CHECK(u[0] == 0x02 && u[1] == 0x03 && u[2] == 0);
    CHECK(u[3] == 0x55 && u[4] == 0xAA && u[39] == 0);
    ds_build_rumble_usb(u, 0xAA, 0x55, true);
    CHECK(u[1] == 0x02 && u[39] == 0x04);

    uint8_t b[DS_OUTPUT_LEN_BT];
    ds_build_rumble_bt(b, 0xAA, 0x55, false, 0x1B);
    CHECK(b[0] == 0x31 && b[1] == 0xB0 && b[2] == 0x10);
    CHECK(b[3] == 0x03 && b[5] == 0x55 && b[6] == 0xAA && b[41] == 0);
    CHECK(get_le32(b + 74) == ref_crc32(0xA2, b, 74));
    ds_build_rumble_bt(b, 0, 0, true, 0);
    CHECK(b[3] == 0x02 && b[41] == 0x04 && b[5] == 0 && b[6] == 0);
    CHECK(get_le32(b + 74) == ref_crc32(0xA2, b, 74));

    CHECK(!ds_uses_vibration_v2(0x0CE6, 0x0214));
    CHECK(ds_uses_vibration_v2(0x0CE6, 0x0215));
    CHECK(ds_uses_vibration_v2(0x0DF2, 0));
}

static void test_steam_info(void)
{
    static const char TXT[] =
        "[slot 0]\r\nname=DualSense Wireless Controller\r\nVID=0x054c\r\nPID=0x0ce6\r\n"
        "type=ps5\r\nhandle=0x1234567890\r\n\r\n"
        "[slot 1]\nname=Xbox = One\nVID=0x045e\nPID=0x02ea\ntype=xboxone\n"
        "[slot 0]\nVID=0x045e\n"          /* duplicate: first wins */
        "[slot 99]\nVID=0x054c\n";        /* out of range: ignored */
    SteamPadInfo info;
    steam_pad_info_parse(TXT, sizeof(TXT) - 1, &info);
    CHECK(info.count == 2);
    CHECK(info.slot[0].vid == 0x054c && info.slot[0].pid == 0x0ce6);
    CHECK(info.slot[1].vid == 0x045e && info.slot[1].pid == 0x02ea);
    CHECK(steam_pad_info_vid_for(&info, 0) == 0x054c);
    CHECK(steam_pad_info_vid_for(&info, 1) == 0x045e);
    CHECK(steam_pad_info_vid_for(&info, 2) == 0);

    static const char ONE[] = "[slot 3]\nVID=0x054c\nPID=0x0df2"; /* no final newline */
    steam_pad_info_parse(ONE, sizeof(ONE) - 1, &info);
    CHECK(info.count == 1 && info.slot[3].pid == 0x0df2);
    CHECK(steam_pad_info_vid_for(&info, 0) == 0x054c);

    steam_pad_info_parse("", 0, &info);
    CHECK(info.count == 0 && steam_pad_info_vid_for(&info, 0) == 0);
}

int main(void)
{
    test_captured_idle();
    for (size_t i = 0; i < sizeof(LAYOUTS) / sizeof(LAYOUTS[0]); i++)
        test_layout(&LAYOUTS[i]);
    test_rejects();
    test_output();
    test_steam_info();
    printf("%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
