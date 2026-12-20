// State shared between the two cores, without locks.
//
//   core 0: J2 (PIO USB device), voltages, key switch, LEDs
//   core 1: J1 (native USB device) and the input ports (PIO USB host), console
//
// Core 0 must never wait with interrupts disabled, because the J2 packet
// handler has to start within about 2 us of a packet. Everything that crosses
// the cores is therefore a plain variable written by one core only, or a
// single-producer single-consumer ring.
#ifndef GATE_D_SHARED_H
#define GATE_D_SHARED_H
#include <stdbool.h>
#include <stdint.h>

enum { TARGET_J1 = 1, TARGET_J2 = 2 };
enum { MODE_J1 = 1, MODE_HOST = 2, MODE_J2 = 4, MODE_ALL = 7 };
enum { EVENT_KEYBOARD = 1, EVENT_MOUSE = 2 };

// Written by core 0.
typedef struct {
    volatile uint32_t mode;         // MODE_* bits chosen at start-up
    volatile uint32_t target;       // where keyboard and mouse input goes: TARGET_J1 or TARGET_J2
    volatile uint32_t vbus_hid_mv, vbus_ctrl_mv, sys_5v_mv;
    volatile uint32_t sys_5v_low_mv; // lowest single 5V_SYS sample of the last 1.5 to 3 seconds
    volatile uint32_t key_presses;  // SW3
    volatile uint32_t j2_keyboard_sent, j2_mouse_sent, j2_events_taken;
    volatile int32_t j2_mouse_dx, j2_mouse_dy; // sum of the movement sent to J2
    volatile uint32_t loop_max_us;  // longest pass of the core 0 loop
} core0_state_t;
extern core0_state_t core0;

// Written by core 1, taken by core 0.
typedef struct {
    volatile uint32_t target;       // 0 = no request
    volatile uint32_t attach;       // 0 = no request, 1 = detach J2, 2 = attach J2 when its 5 V is present
    volatile uint32_t stats_reset;
} core0_request_t;
extern core0_request_t request;

// Keyboard and mouse input for J2: core 1 puts, core 0 takes.
typedef struct {
    uint8_t kind;    // EVENT_KEYBOARD: data = 8-byte boot report. EVENT_MOUSE: data = buttons, dx, dy, wheel.
    uint8_t data[8];
} input_event_t;
bool events_put(const input_event_t *event);
bool events_take(input_event_t *event);
extern volatile uint32_t events_dropped;

// Log text from core 0, printed by core 1.
void log0_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
unsigned log0_take(char *text, unsigned max);

// A mouse report that could not be sent yet keeps its movement here, so a
// slow host loses resolution in time but no distance.
typedef struct {
    uint8_t buttons, sent_buttons;
    int32_t dx, dy, wheel;
} mouse_pending_t;
void mouse_pending_add(mouse_pending_t *pending, uint8_t buttons, int dx, int dy, int wheel);
bool mouse_pending_has(const mouse_pending_t *pending);
// Fill a 5-byte report (buttons, x, y, wheel, pan) with as much as fits.
void mouse_pending_peek(const mouse_pending_t *pending, uint8_t report[5]);
// The report from mouse_pending_peek() was accepted for sending.
void mouse_pending_commit(mouse_pending_t *pending, const uint8_t report[5]);
#endif
