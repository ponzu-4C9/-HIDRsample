// USB descriptors of the J2 ("CTRL") port: boot keyboard, boot mouse and a
// vendor-defined HID interface that carries numbered test reports.
// The USB IDs are development values and must not be shipped.
#include <string.h>
#include "pico/unique_id.h"
#include "tusb.h"
#include "j2_descriptors.h"

enum { J2_VID = 0xCAFE, J2_PID = 0x4D12 };

const uint8_t j2_desc_device[18] = {
    18, TUSB_DESC_DEVICE, U16_TO_U8S_LE(0x0200), 0, 0, 0, 64,
    U16_TO_U8S_LE(J2_VID), U16_TO_U8S_LE(J2_PID), U16_TO_U8S_LE(0x0100),
    1, 2, 3, 1,
};

static const uint8_t report_keyboard[] = { TUD_HID_REPORT_DESC_KEYBOARD() };
#ifdef MOUSE_V2
#include "v2.h"
static const uint8_t report_mouse[] = { V2_MOUSE_DESCRIPTOR };
#define MOUSE_PROTOCOL HID_ITF_PROTOCOL_NONE
#else
static const uint8_t report_mouse[] = { TUD_HID_REPORT_DESC_MOUSE() };
#define MOUSE_PROTOCOL HID_ITF_PROTOCOL_MOUSE
#endif
static const uint8_t report_vendor[] = {
    0x06, 0x00, 0xFF,                   // Usage Page (vendor 0xFF00)
    0x09, 0x01,                         // Usage 1
    0xA1, 0x01,                         // Collection (Application)
    0x15, 0x00, 0x26, 0xFF, 0x00,       //   Logical 0..255
    0x75, 0x08,                         //   8-bit fields
    0x95, J2_VENDOR_REPORT_SIZE, 0x09, 0x02, 0x81, 0x02,   // Input: numbered test report
    0x95, J2_VENDOR_COMMAND_SIZE, 0x09, 0x03, 0x91, 0x02,  // Output: command
    0xC0,
};

enum { ITF_LEN = 9 + 9 + 7, CONFIG_LEN = 9 + J2_ITF_COUNT * ITF_LEN };

#define HID_INTERFACE(num, subclass, protocol, report, endpoint, size) \
    9, TUSB_DESC_INTERFACE, num, 0, 1, TUSB_CLASS_HID, subclass, protocol, 0, \
    9, HID_DESC_TYPE_HID, U16_TO_U8S_LE(0x0111), 0, 1, HID_DESC_TYPE_REPORT, U16_TO_U8S_LE(sizeof(report)), \
    7, TUSB_DESC_ENDPOINT, endpoint, TUSB_XFER_INTERRUPT, U16_TO_U8S_LE(size), 1

const uint8_t j2_desc_config[CONFIG_LEN] = {
    9, TUSB_DESC_CONFIGURATION, U16_TO_U8S_LE(CONFIG_LEN), J2_ITF_COUNT, 1, 0, 0x80, 250,
    HID_INTERFACE(J2_ITF_KEYBOARD, HID_SUBCLASS_BOOT, HID_ITF_PROTOCOL_KEYBOARD, report_keyboard, 0x81, 8),
    HID_INTERFACE(J2_ITF_MOUSE, MOUSE_PROTOCOL ? HID_SUBCLASS_BOOT : 0, MOUSE_PROTOCOL, report_mouse, 0x82, 8),
    HID_INTERFACE(J2_ITF_VENDOR, 0, 0, report_vendor, 0x83, J2_VENDOR_REPORT_SIZE),
};
const uint16_t j2_desc_config_len = CONFIG_LEN;

const uint8_t *j2_desc_hid_report(uint16_t itf, uint16_t *len) {
    switch (itf) {
    case J2_ITF_KEYBOARD: *len = sizeof(report_keyboard); return report_keyboard;
    case J2_ITF_MOUSE: *len = sizeof(report_mouse); return report_mouse;
    case J2_ITF_VENDOR: *len = sizeof(report_vendor); return report_vendor;
    default: return NULL;
    }
}

const uint8_t *j2_desc_hid(uint16_t itf, uint16_t *len) {
    if (itf >= J2_ITF_COUNT) return NULL;
    *len = 9;
    return &j2_desc_config[9 + itf * ITF_LEN + 9];
}

uint16_t j2_report_size(uint16_t itf) {
    switch (itf) {
    case J2_ITF_KEYBOARD: return J2_KEYBOARD_REPORT_SIZE;
    case J2_ITF_MOUSE: return J2_MOUSE_REPORT_SIZE;
    case J2_ITF_VENDOR: return J2_VENDOR_REPORT_SIZE;
    default: return 0;
    }
}

const uint8_t *j2_desc_string(uint8_t index, uint16_t *len) {
    static uint8_t buffer[2 + 2 * 32];
    char serial[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    const char *text;
    switch (index) {
    case 0:
        buffer[0] = 4; buffer[1] = TUSB_DESC_STRING; buffer[2] = 0x09; buffer[3] = 0x04;
        *len = 4;
        return buffer;
    case 1: text = "HID_spf dev"; break;
    case 2: text = "HID_spf V2 gate D (J2)"; break;
    case 3:
        pico_get_unique_board_id_string(serial, sizeof(serial));
        text = serial;
        break;
    default: return NULL;
    }
    size_t count = strlen(text);
    if (count > 32) count = 32;
    buffer[0] = (uint8_t)(2 + 2 * count);
    buffer[1] = TUSB_DESC_STRING;
    for (size_t n = 0; n < count; ++n) {
        buffer[2 + 2 * n] = (uint8_t)text[n];
        buffer[3 + 2 * n] = 0;
    }
    *len = buffer[0];
    return buffer;
}
