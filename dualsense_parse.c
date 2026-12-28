/*
 * DualSense report layouts.
 *
 * Sources followed:
 *  - Linux drivers/hid/hid-playstation.c: struct dualsense_input_report,
 *    struct dualsense_output_report_{common,usb,bt}, dualsense_parse_report(),
 *    dualsense_output_worker(), dualsense_send_output_report().
 *  - SDL2 src/joystick/hidapi/SDL_hidapi_ps5.c: PS5SimpleStatePacket_t (the short
 *    Bluetooth 0x01 report, which the kernel does not handle) and the 48-byte
 *    USB output length.
 */
#include "dualsense_parse.h"

#include <string.h>

/* HIDP header bytes that seed the Bluetooth CRC (PS_INPUT/OUTPUT_CRC32_SEED) */
#define DS_CRC_SEED_INPUT   0xA1u
#define DS_CRC_SEED_OUTPUT  0xA2u

/* DS_OUTPUT_VALID_FLAG* */
#define DS_FLAG0_COMPATIBLE_VIBRATION   0x01u
#define DS_FLAG0_HAPTICS_SELECT         0x02u
#define DS_FLAG2_COMPATIBLE_VIBRATION2  0x04u
#define DS_OUTPUT_TAG                   0x10u

/* Offsets in struct dualsense_output_report_common */
#define DS_OUT_VALID_FLAG0  0
#define DS_OUT_MOTOR_RIGHT  2
#define DS_OUT_MOTOR_LEFT   3
#define DS_OUT_VALID_FLAG2  38

uint32_t ds_bt_crc32(uint8_t seed, const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu ^ seed;
    for (int bit = 0; bit < 8; bit++)
        crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    for (size_t i = 0; i < len; i++)
    {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static int16_t map_axis_x(uint8_t v)
{
    return (int16_t)((int)v * 257 - 32768);
}

/* DualSense 0x00 = up, XInput positive = up */
static int16_t map_axis_y(uint8_t v)
{
    return (int16_t)(32767 - (int)v * 257);
}

/* b[0]: hat (low nibble) + face buttons, b[1]: shoulders/menu/thumbs, b[2]: PS/touchpad */
static uint16_t map_buttons(const uint8_t *b, bool touchpad_as_back)
{
    static const uint16_t hat[8] = {
        DS_BTN_DPAD_UP,
        DS_BTN_DPAD_UP | DS_BTN_DPAD_RIGHT,
        DS_BTN_DPAD_RIGHT,
        DS_BTN_DPAD_DOWN | DS_BTN_DPAD_RIGHT,
        DS_BTN_DPAD_DOWN,
        DS_BTN_DPAD_DOWN | DS_BTN_DPAD_LEFT,
        DS_BTN_DPAD_LEFT,
        DS_BTN_DPAD_UP | DS_BTN_DPAD_LEFT
    };

    uint16_t w = 0;
    uint8_t dir = b[0] & 0x0Fu;
    if (dir < 8)
        w |= hat[dir];

    if (b[0] & 0x10) w |= DS_BTN_SQUARE;
    if (b[0] & 0x20) w |= DS_BTN_CROSS;
    if (b[0] & 0x40) w |= DS_BTN_CIRCLE;
    if (b[0] & 0x80) w |= DS_BTN_TRIANGLE;
    if (b[1] & 0x01) w |= DS_BTN_L1;
    if (b[1] & 0x02) w |= DS_BTN_R1;
    if (b[1] & 0x10) w |= DS_BTN_BACK;
    if (b[1] & 0x20) w |= DS_BTN_START;
    if (b[1] & 0x40) w |= DS_BTN_L3;
    if (b[1] & 0x80) w |= DS_BTN_R3;
    if (touchpad_as_back && (b[2] & 0x02)) w |= DS_BTN_BACK;
    return w;
}

static void map_sticks(const uint8_t *p, DsPadState *s)
{
    s->lx = map_axis_x(p[0]);
    s->ly = map_axis_y(p[1]);
    s->rx = map_axis_x(p[2]);
    s->ry = map_axis_y(p[3]);
}

/* struct dualsense_input_report: LX LY RX RY L2 R2 seq buttons[4] ... */
static void parse_full(const uint8_t *p, bool touchpad_as_back, DsPadState *s)
{
    map_sticks(p, s);
    s->lt = p[4];
    s->rt = p[5];
    s->buttons = map_buttons(p + 7, touchpad_as_back);
}

/* PS5SimpleStatePacket_t: LX LY RX RY buttons[3] L2 R2 */
static void parse_simple(const uint8_t *p, bool touchpad_as_back, DsPadState *s)
{
    map_sticks(p, s);
    s->buttons = map_buttons(p + 4, touchpad_as_back);
    s->lt = p[7];
    s->rt = p[8];
    /* As SDL does: fall back to the digital L2/R2 bits if the analog value is 0 */
    if (s->lt == 0 && (p[5] & 0x04)) s->lt = 0xFF;
    if (s->rt == 0 && (p[5] & 0x08)) s->rt = 0xFF;
}

bool ds_parse_report(const uint8_t *buf, size_t len, DsTransport transport,
                     bool touchpad_as_back, DsPadState *out)
{
    if (!buf || !out || len == 0)
        return false;

    if (transport == DS_TRANSPORT_USB)
    {
        if (buf[0] != 0x01 || len < DS_INPUT_LEN_USB)
            return false;
        parse_full(buf + 1, touchpad_as_back, out);
        return true;
    }

    if (buf[0] == 0x31 && len >= DS_INPUT_LEN_BT)
    {
        const uint8_t *c = buf + DS_INPUT_LEN_BT - 4;
        uint32_t want = (uint32_t)c[0] | ((uint32_t)c[1] << 8) |
                        ((uint32_t)c[2] << 16) | ((uint32_t)c[3] << 24);
        if (ds_bt_crc32(DS_CRC_SEED_INPUT, buf, DS_INPUT_LEN_BT - 4) != want)
            return false;
        parse_full(buf + 2, touchpad_as_back, out);
        return true;
    }

    /* Sent until the pad is switched to 0x31 reports. 10 bytes on the wire, but
     * Windows pads every read to the longest input report (78). */
    if (buf[0] == 0x01 && len >= 10)
    {
        parse_simple(buf + 1, touchpad_as_back, out);
        return true;
    }

    return false;
}

static void fill_rumble(uint8_t *common, uint8_t low, uint8_t high, bool vibration_v2)
{
    common[DS_OUT_VALID_FLAG0] = DS_FLAG0_HAPTICS_SELECT;
    if (vibration_v2)
        common[DS_OUT_VALID_FLAG2] = DS_FLAG2_COMPATIBLE_VIBRATION2;
    else
        common[DS_OUT_VALID_FLAG0] |= DS_FLAG0_COMPATIBLE_VIBRATION;
    common[DS_OUT_MOTOR_RIGHT] = high;
    common[DS_OUT_MOTOR_LEFT]  = low;
}

void ds_build_rumble_usb(uint8_t out[DS_OUTPUT_LEN_USB], uint8_t low, uint8_t high,
                         bool vibration_v2)
{
    memset(out, 0, DS_OUTPUT_LEN_USB);
    out[0] = 0x02;
    fill_rumble(out + 1, low, high, vibration_v2);
}

void ds_build_rumble_bt(uint8_t out[DS_OUTPUT_LEN_BT], uint8_t low, uint8_t high,
                        bool vibration_v2, uint8_t seq)
{
    memset(out, 0, DS_OUTPUT_LEN_BT);
    out[0] = 0x31;
    out[1] = (uint8_t)((seq & 0x0Fu) << 4);
    out[2] = DS_OUTPUT_TAG;
    fill_rumble(out + 3, low, high, vibration_v2);

    uint32_t crc = ds_bt_crc32(DS_CRC_SEED_OUTPUT, out, DS_OUTPUT_LEN_BT - 4);
    out[74] = (uint8_t)crc;
    out[75] = (uint8_t)(crc >> 8);
    out[76] = (uint8_t)(crc >> 16);
    out[77] = (uint8_t)(crc >> 24);
}

bool ds_uses_vibration_v2(uint16_t pid, uint16_t update_version)
{
    /* hid-playstation.c: the Edge always does, the original from feature version 2.21 */
    return pid == 0x0DF2u || update_version >= 0x0215u;
}
