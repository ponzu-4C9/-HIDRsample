// USB descriptors of the J2 ("CTRL") port, served by j2_device.c.
#ifndef J2_DESCRIPTORS_H
#define J2_DESCRIPTORS_H
#include <stdint.h>

enum {
    J2_ITF_KEYBOARD = 0, J2_ITF_MOUSE = 1, J2_ITF_VENDOR = 2, J2_ITF_COUNT = 3,
    J2_KEYBOARD_REPORT_SIZE = 8,
#ifdef MOUSE_V2
    J2_MOUSE_REPORT_SIZE = 8,
#else
    J2_MOUSE_REPORT_SIZE = 5,
#endif
    J2_VENDOR_REPORT_SIZE = 32,
    J2_VENDOR_COMMAND_SIZE = 8,
};

extern const uint8_t j2_desc_device[18];
extern const uint8_t j2_desc_config[];
extern const uint16_t j2_desc_config_len;

// Each returns NULL for an unknown interface or index.
const uint8_t *j2_desc_hid_report(uint16_t itf, uint16_t *len);
const uint8_t *j2_desc_hid(uint16_t itf, uint16_t *len);
const uint8_t *j2_desc_string(uint8_t index, uint16_t *len);
uint16_t j2_report_size(uint16_t itf);
#endif
