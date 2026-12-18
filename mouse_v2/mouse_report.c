#include "mouse_report.h"
#include <string.h>

static uint16_t u16(const uint8_t *p) { return p[0] | (uint16_t)p[1] << 8; }
static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

void mouse_scale_set(mouse_scale_t *state, uint16_t factor) {
    if (state->factor != factor) {
        state->factor = factor;
        state->remainder[0] = state->remainder[1] = 0;
    }
}

bool mouse_scale_pending(const mouse_scale_t *state) {
    for (unsigned i = 0; i < 2; ++i)
        if (state->remainder[i] >= MOUSE_SCALE_UNIT || state->remainder[i] <= -MOUSE_SCALE_UNIT) return true;
    return false;
}

void mouse_scale_prepare(const mouse_scale_t *state, const uint8_t input[MOUSE_REPORT_SIZE],
                         uint8_t output[MOUSE_REPORT_SIZE], mouse_scale_t *next) {
    *next = *state;
    memmove(output, input, MOUSE_REPORT_SIZE);
    for (unsigned i = 0; i < 2; ++i) { // X, then Y
        unsigned offset = MOUSE_OFFSET_X + 2 * i;
        int32_t scaled = (int32_t)(int16_t)u16(input + offset) * state->factor + state->remainder[i];
        int32_t sent = scaled / MOUSE_SCALE_UNIT;
        if (sent > MOUSE_XY_LIMIT) sent = MOUSE_XY_LIMIT;
        if (sent < -MOUSE_XY_LIMIT) sent = -MOUSE_XY_LIMIT;
        put16(output + offset, (uint16_t)sent);
        next->remainder[i] = scaled - sent * MOUSE_SCALE_UNIT;
    }
}

void mouse_report_idle(uint16_t buttons, uint8_t report[MOUSE_REPORT_SIZE]) {
    memset(report, 0, MOUSE_REPORT_SIZE);
    report[0] = MOUSE_REPORT_ID;
    put16(report + MOUSE_OFFSET_BUTTONS, buttons);
}

uint16_t mouse_report_buttons(const uint8_t report[MOUSE_REPORT_SIZE]) {
    return u16(report + MOUSE_OFFSET_BUTTONS);
}

bool mouse_report_motion(const uint8_t report[MOUSE_REPORT_SIZE]) {
    for (unsigned i = MOUSE_OFFSET_X; i < MOUSE_REPORT_SIZE; ++i)
        if (report[i]) return true;
    return false;
}

void mouse_report_merge(const uint8_t physical[MOUSE_REPORT_SIZE],
                        const uint8_t software[MOUSE_REPORT_SIZE],
                        uint8_t output[MOUSE_REPORT_SIZE],
                        uint8_t remainder[MOUSE_REPORT_SIZE]) {
    mouse_report_idle(mouse_report_buttons(physical) | mouse_report_buttons(software), output);
    mouse_report_idle(0, remainder);
    // Axes 0 and 1 are X and Y (16 bit); axes 2 and 3 are wheel and pan (8 bit).
    for (unsigned axis = 0; axis < 4; ++axis) {
        bool wide = axis < 2;
        unsigned offset = wide ? MOUSE_OFFSET_X + 2 * axis : MOUSE_OFFSET_WHEEL + (axis - 2);
        int32_t a = wide ? (int16_t)u16(physical + offset) : (int8_t)physical[offset];
        int32_t b = wide ? (int16_t)u16(software + offset) : (int8_t)software[offset];
        int32_t limit = wide ? MOUSE_XY_LIMIT : MOUSE_WHEEL_LIMIT;
        int32_t sum = a + b;
        int32_t sent = sum > limit ? limit : sum < -limit ? -limit : sum;
        if (wide) {
            put16(output + offset, (uint16_t)sent);
            put16(remainder + offset, (uint16_t)(sum - sent));
        } else {
            output[offset] = (uint8_t)sent;
            remainder[offset] = (uint8_t)(sum - sent);
        }
    }
}
