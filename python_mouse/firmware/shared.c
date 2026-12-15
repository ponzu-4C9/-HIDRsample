#include <stdarg.h>
#include <stdio.h>
#include "shared.h"

core0_state_t core0;
core0_request_t request;

// ---------------------------------------------------------------------------
// Input events: core 1 -> core 0
// ---------------------------------------------------------------------------
enum { EVENT_SLOTS = 64 }; // power of two
static input_event_t event_slot[EVENT_SLOTS];
static volatile uint32_t event_head, event_tail; // head: next to write (core 1); tail: next to read (core 0)
volatile uint32_t events_dropped;

bool events_put(const input_event_t *event) {
    const uint32_t head = event_head;
    if (head - event_tail >= EVENT_SLOTS) {
        ++events_dropped;
        return false;
    }
    event_slot[head % EVENT_SLOTS] = *event;
    event_head = head + 1;
    return true;
}

bool events_take(input_event_t *event) {
    const uint32_t tail = event_tail;
    if (tail == event_head) return false;
    *event = event_slot[tail % EVENT_SLOTS];
    event_tail = tail + 1;
    return true;
}

// ---------------------------------------------------------------------------
// Log text: core 0 -> core 1
// ---------------------------------------------------------------------------
enum { LOG_SIZE = 4096 }; // power of two
static char log_text[LOG_SIZE];
static volatile uint32_t log_head, log_tail;

void log0_printf(const char *format, ...) {
    char line[160];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length <= 0) return;
    if (length >= (int)sizeof(line)) length = sizeof(line) - 1;
    const uint32_t head = log_head;
    if (LOG_SIZE - (head - log_tail) < (uint32_t)length) return; // full: drop the line
    for (int n = 0; n < length; ++n) log_text[(head + (uint32_t)n) % LOG_SIZE] = line[n];
    log_head = head + (uint32_t)length;
}

unsigned log0_take(char *text, unsigned max) {
    const uint32_t tail = log_tail, head = log_head;
    unsigned count = head - tail;
    if (count > max) count = max;
    for (unsigned n = 0; n < count; ++n) text[n] = log_text[(tail + n) % LOG_SIZE];
    log_tail = tail + count;
    return count;
}

// ---------------------------------------------------------------------------
// Mouse movement waiting to be sent
// ---------------------------------------------------------------------------
static int8_t clamp8(int32_t value) {
    return (int8_t)(value > 127 ? 127 : value < -127 ? -127 : value);
}

void mouse_pending_add(mouse_pending_t *pending, uint8_t buttons, int dx, int dy, int wheel) {
    pending->buttons = buttons;
    pending->dx += dx;
    pending->dy += dy;
    pending->wheel += wheel;
}

bool mouse_pending_has(const mouse_pending_t *pending) {
    return pending->buttons != pending->sent_buttons || pending->dx || pending->dy || pending->wheel;
}

void mouse_pending_peek(const mouse_pending_t *pending, uint8_t report[5]) {
    report[0] = pending->buttons;
    report[1] = (uint8_t)clamp8(pending->dx);
    report[2] = (uint8_t)clamp8(pending->dy);
    report[3] = (uint8_t)clamp8(pending->wheel);
    report[4] = 0;
}

void mouse_pending_commit(mouse_pending_t *pending, const uint8_t report[5]) {
    pending->sent_buttons = report[0];
    pending->dx -= (int8_t)report[1];
    pending->dy -= (int8_t)report[2];
    pending->wheel -= (int8_t)report[3];
}
