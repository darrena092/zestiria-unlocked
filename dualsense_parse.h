#pragma once

/*
 * DualSense report parsing and output-report building.
 *
 * Pure C with no Windows dependency, so it also compiles natively for
 * tests/test_dualsense_parse.c (`make test`).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Same bit values as XINPUT_GAMEPAD_* (dualsense.c asserts this) */
#define DS_BTN_DPAD_UP     0x0001u
#define DS_BTN_DPAD_DOWN   0x0002u
#define DS_BTN_DPAD_LEFT   0x0004u
#define DS_BTN_DPAD_RIGHT  0x0008u
#define DS_BTN_START       0x0010u /* Options */
#define DS_BTN_BACK        0x0020u /* Create (and touchpad click, if enabled) */
#define DS_BTN_L3          0x0040u
#define DS_BTN_R3          0x0080u
#define DS_BTN_L1          0x0100u
#define DS_BTN_R1          0x0200u
#define DS_BTN_CROSS       0x1000u /* A */
#define DS_BTN_CIRCLE      0x2000u /* B */
#define DS_BTN_SQUARE      0x4000u /* X */
#define DS_BTN_TRIANGLE    0x8000u /* Y */

/* Input report lengths, as the HID caps give them (report id included) */
#define DS_INPUT_LEN_USB   64u
#define DS_INPUT_LEN_BT    78u

#define DS_OUTPUT_LEN_USB  48u
#define DS_OUTPUT_LEN_BT   78u

typedef enum {
    DS_TRANSPORT_USB = 0,
    DS_TRANSPORT_BT  = 1
} DsTransport;

typedef struct {
    uint16_t buttons;        /* DS_BTN_* */
    int16_t  lx, ly, rx, ry; /* XInput convention: up and right are positive */
    uint8_t  lt, rt;
} DsPadState;

/* Decode one input report. Returns false (out untouched) if it is not a valid
 * gamepad report for this transport. */
bool ds_parse_report(const uint8_t *buf, size_t len, DsTransport transport,
                     bool touchpad_as_back, DsPadState *out);

/* Build a rumble report. low = left/heavy motor, high = right/light motor.
 * vibration_v2 selects the newer firmware's rumble mode (see ds_uses_vibration_v2). */
void ds_build_rumble_usb(uint8_t out[DS_OUTPUT_LEN_USB], uint8_t low, uint8_t high,
                         bool vibration_v2);
void ds_build_rumble_bt(uint8_t out[DS_OUTPUT_LEN_BT], uint8_t low, uint8_t high,
                        bool vibration_v2, uint8_t seq);

/* CRC32 over a Bluetooth report, seeded with its HIDP header byte. */
uint32_t ds_bt_crc32(uint8_t seed, const uint8_t *data, size_t len);

/* Rumble mode for a product id and the update version from feature report 0x20. */
bool ds_uses_vibration_v2(uint16_t pid, uint16_t update_version);
