// USB descriptors of the J1 ("HID") port, served by TinyUSB:
// a serial port for the log and commands, a boot keyboard and a boot mouse.
// The USB IDs are development values and must not be shipped.
#include <string.h>
#include "pico/unique_id.h"
#include "tusb.h"

enum { J1_VID = 0xCAFE, J1_PID = 0x4D11 };
enum { ITF_CDC = 0, ITF_CDC_DATA, ITF_KEYBOARD, ITF_MOUSE, ITF_TOTAL };
enum { EP_CDC_NOTIFY = 0x81, EP_CDC_OUT = 0x02, EP_CDC_IN = 0x82, EP_KEYBOARD = 0x83, EP_MOUSE = 0x84 };
enum { CONFIG_LEN = TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + 2 * TUD_HID_DESC_LEN };

static const tusb_desc_device_t device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC, // interface association descriptors are used
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = J1_VID,
    .idProduct = J1_PID,
    .bcdDevice = 0x0100,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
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

static const uint8_t configuration[CONFIG_LEN] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_TOTAL, 0, CONFIG_LEN, 0, 500),
    TUD_CDC_DESCRIPTOR(ITF_CDC, 4, EP_CDC_NOTIFY, 8, EP_CDC_OUT, EP_CDC_IN, 64),
    TUD_HID_DESCRIPTOR(ITF_KEYBOARD, 0, HID_ITF_PROTOCOL_KEYBOARD, sizeof(report_keyboard), EP_KEYBOARD, 8, 1),
    TUD_HID_DESCRIPTOR(ITF_MOUSE, 0, MOUSE_PROTOCOL, sizeof(report_mouse), EP_MOUSE, 8, 1),
};

const uint8_t *tud_descriptor_device_cb(void) { return (const uint8_t *)&device; }

const uint8_t *tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return configuration;
}

const uint8_t *tud_hid_descriptor_report_cb(uint8_t instance) {
    return instance == 0 ? report_keyboard : report_mouse;
}

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    static uint16_t buffer[1 + 32];
    char serial[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    const char *text;
    switch (index) {
    case 0:
        buffer[0] = (uint16_t)(TUSB_DESC_STRING << 8 | 4);
        buffer[1] = 0x0409;
        return buffer;
    case 1: text = "HID_spf dev"; break;
    case 2: text = "HID_spf V2 gate D (J1)"; break;
    case 3:
        pico_get_unique_board_id_string(serial, sizeof(serial));
        text = serial;
        break;
    case 4: text = "gate D log"; break;
    default: return NULL;
    }
    size_t count = strlen(text);
    if (count > 32) count = 32;
    for (size_t n = 0; n < count; ++n) buffer[1 + n] = (uint8_t)text[n];
    buffer[0] = (uint16_t)(TUSB_DESC_STRING << 8 | (2 + 2 * count));
    return buffer;
}
