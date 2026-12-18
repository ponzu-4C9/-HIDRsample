// USB descriptors of port 2 (J2): a boot keyboard and a boot mouse.
// The IDs and names come from usb_identity.h.
#include <string.h>
#include "pico/unique_id.h"
#include "tusb.h"
#include "j2_descriptors.h"
#include "usb_identity.h"


const uint8_t j2_desc_device[18] = {
    18, TUSB_DESC_DEVICE, U16_TO_U8S_LE(0x0200), 0, 0, 0, 64,
    U16_TO_U8S_LE(USB_VID), U16_TO_U8S_LE(USB_PID_PORT2), U16_TO_U8S_LE(0x0100),
    1, 2, 3, 1,
};

static const uint8_t report_keyboard[] = { TUD_HID_REPORT_DESC_KEYBOARD() };
static const uint8_t report_mouse[] = { TUD_HID_REPORT_DESC_MOUSE() };

enum { ITF_LEN = 9 + 9 + 7, CONFIG_LEN = 9 + J2_ITF_COUNT * ITF_LEN };

#define HID_INTERFACE(num, subclass, protocol, report, endpoint, size) \
    9, TUSB_DESC_INTERFACE, num, 0, 1, TUSB_CLASS_HID, subclass, protocol, 0, \
    9, HID_DESC_TYPE_HID, U16_TO_U8S_LE(0x0111), 0, 1, HID_DESC_TYPE_REPORT, U16_TO_U8S_LE(sizeof(report)), \
    7, TUSB_DESC_ENDPOINT, endpoint, TUSB_XFER_INTERRUPT, U16_TO_U8S_LE(size), 1

const uint8_t j2_desc_config[CONFIG_LEN] = {
    9, TUSB_DESC_CONFIGURATION, U16_TO_U8S_LE(CONFIG_LEN), J2_ITF_COUNT, 1, 0, 0x80, 250,
    HID_INTERFACE(J2_ITF_KEYBOARD, HID_SUBCLASS_BOOT, HID_ITF_PROTOCOL_KEYBOARD, report_keyboard, 0x81, 8),
    HID_INTERFACE(J2_ITF_MOUSE, HID_SUBCLASS_BOOT, HID_ITF_PROTOCOL_MOUSE, report_mouse, 0x82, 8),
};
const uint16_t j2_desc_config_len = CONFIG_LEN;

const uint8_t *j2_desc_hid_report(uint16_t itf, uint16_t *len) {
    switch (itf) {
    case J2_ITF_KEYBOARD: *len = sizeof(report_keyboard); return report_keyboard;
    case J2_ITF_MOUSE: *len = sizeof(report_mouse); return report_mouse;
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
    case 1: text = USB_MANUFACTURER; break;
    case 2: text = USB_PRODUCT_PORT2; break;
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
