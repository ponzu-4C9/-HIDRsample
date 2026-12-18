// The mouse report used inside this firmware (it came from a Logitech C543 receiver's
// Report ID 2). The PC gets the standard boot mouse report instead (v2.c): buttons 1 to 5,
// X, Y, wheel and pan, each -127 to 127. MOUSE_XY_LIMIT keeps X and Y in that range; larger
// movements are carried over to the next reports.
//
//   byte  0      report ID (2)
//   bytes 1..2   buttons, one bit each (16 buttons)
//   bytes 3..4   X movement, signed 16 bit
//   bytes 5..6   Y movement, signed 16 bit
//   byte  7      vertical wheel, signed 8 bit
//   byte  8      horizontal wheel (pan), signed 8 bit
//
// All multi-byte values are little endian.
#ifndef HID_MOUSE_REPORT_H
#define HID_MOUSE_REPORT_H
#include <stdbool.h>
#include <stdint.h>

#define MOUSE_VENDOR_ID 0x046d
#define MOUSE_PRODUCT_ID 0xc543

#define MOUSE_REPORT_SIZE 9
enum {
    MOUSE_REPORT_ID = 2,
    MOUSE_OFFSET_BUTTONS = 1,
    MOUSE_OFFSET_X = 3,
    MOUSE_OFFSET_Y = 5,
    MOUSE_OFFSET_WHEEL = 7,
    MOUSE_OFFSET_PAN = 8,
};
// Largest movement one report to the PC can carry. -128 is not used, so a value can
// always be negated.
#define MOUSE_XY_LIMIT 127
#define MOUSE_WHEEL_LIMIT 127

// Speed scaling of the physical mouse ("scale" command), in thousandths.
#define MOUSE_SCALE_UNIT 1000
#define MOUSE_SCALE_MAX 32767
typedef struct {
    uint16_t factor;      // thousandths; 1000 = 1.0
    int32_t remainder[2]; // X and Y movement not sent yet, in thousandths of a count
} mouse_scale_t;

void mouse_scale_set(mouse_scale_t *state, uint16_t factor);
// True while at least one whole count is still waiting in the remainder.
bool mouse_scale_pending(const mouse_scale_t *state);
// Preview only. Commit *next after USB accepts the report, so retries do not
// consume fractional motion. input/output may be the same buffer.
void mouse_scale_prepare(const mouse_scale_t *state, const uint8_t input[MOUSE_REPORT_SIZE],
                         uint8_t output[MOUSE_REPORT_SIZE], mouse_scale_t *next);

// A report with the given buttons and no movement.
void mouse_report_idle(uint16_t buttons, uint8_t report[MOUSE_REPORT_SIZE]);
uint16_t mouse_report_buttons(const uint8_t report[MOUSE_REPORT_SIZE]);
// True if the report carries any X/Y/wheel/pan movement.
bool mouse_report_motion(const uint8_t report[MOUSE_REPORT_SIZE]);
// Add a physical and a software report. The physical report is consumed in
// full. Software motion that does not fit is returned in `remainder` for the
// next transfer instead of wrapping or being discarded. Inputs must fit the
// ranges (X/Y and wheels +/-127).
void mouse_report_merge(const uint8_t physical[MOUSE_REPORT_SIZE],
                        const uint8_t software[MOUSE_REPORT_SIZE],
                        uint8_t output[MOUSE_REPORT_SIZE],
                        uint8_t remainder[MOUSE_REPORT_SIZE]);
#endif
