// USB descriptors of port 2 (J2), served by j2_device.c.
#ifndef J2_DESCRIPTORS_H
#define J2_DESCRIPTORS_H
#include <stdint.h>

enum {
    J2_ITF_KEYBOARD = 0, J2_ITF_MOUSE = 1, J2_ITF_COUNT = 2,
    J2_KEYBOARD_REPORT_SIZE = 8,
    J2_MOUSE_REPORT_SIZE = 5,
    J2_CONTROL_DATA_SIZE = 32, // largest data stage of a SET_REPORT the firmware accepts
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
