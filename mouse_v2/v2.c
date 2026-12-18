#include <string.h>
#include "pico/stdlib.h"
#include "tusb.h"
#include "j2_device.h"
#include "mouse_report.h"
#include "v2.h"
#include "telemetry.h"
#include "prof.h"

// Only core 1 runs the V1 command engine. Core 0 owns J2 and returns
// the mailbox after a USB ACK, or marks the transfer failed on unplug.
enum { FREE, SUBMIT, ACK, FAILED };
static volatile unsigned state;
static volatile bool online;
static uint8_t packet[5];

void v2_j2_task(void) {
    static bool armed;
    static uint32_t before;
    online = j2_configured();
    if (state != SUBMIT) return;
    __dmb();
    if (!online) {
        armed = false;
        state = FAILED;
    } else if (!armed) {
        before = j2_reports_sent(J2_EP_MOUSE);
        armed = j2_report(J2_EP_MOUSE, packet, sizeof(packet));
    } else if (!j2_report_busy(J2_EP_MOUSE)) {
        if (j2_reports_sent(J2_EP_MOUSE) == before) {
            armed = false;
            state = FAILED;
            return;
        }
        ++core0.j2_mouse_sent;
        armed = false;
        __dmb();
        state = ACK;
    }
}

bool v2_replies(void) {
    uint8_t reply[CTRL_FRAME_SIZE];
    bool wrote = false;
    while (control_tx_peek(reply) && tud_cdc_write_available() >= sizeof(reply)) {
        tud_cdc_write(reply, sizeof(reply));
        control_tx_pop();
        wrote = true;
    }
    unsigned length;
    const uint8_t *data = telemetry_reply(&length);
    if (length && tud_cdc_write_available() >= length) {
        tud_cdc_write(data, length);
        telemetry_sent();
        wrote = true;
    }
    return wrote;
}

static bool j1_active;
static unsigned flight;
static mouse_scale_t scale = {.factor = MOUSE_SCALE_UNIT};

void tud_hid_report_complete_cb(uint8_t instance, const uint8_t *report, uint16_t len) {
    (void)report;
    (void)len;
    if (instance != 1) return;
    prof_phase(PROF_PHASE_HID);
    telemetry_finish(TARGET_J1, true);
    j1_active = false;
    if (flight == TARGET_J1) {
        control_completed();
        flight = 0;
    }
}

// data: the internal report without its ID (buttons 16 bit, X 16 bit, Y 16 bit, wheel, pan),
// X and Y already within +/-127. The PC gets the standard boot mouse report.
static bool send_mouse(unsigned port, unsigned instance, const uint8_t data[8]) {
    const uint8_t boot[5] = {(uint8_t)(data[0] & 0x1f), data[2], data[4], data[6], data[7]};
    if (port == TARGET_J1) {
        if (!tud_hid_n_report(instance, 0, boot, sizeof(boot))) return false;
        j1_active = true;
    } else {
        if (state != FREE || !online) return false;
        memcpy(packet, boot, sizeof(packet));
        __dmb();
        state = SUBMIT;
    }
    return true;
}

void v2_forward(mouse_pending_t *pending, unsigned target, unsigned instance) {
    static unsigned previous, release;
    if (state == ACK || state == FAILED) {
        telemetry_finish(TARGET_J2, state == ACK);
        if (state == FAILED) control_set_ready(false);
        else if (flight == TARGET_J2) control_completed();
        if (flight == TARGET_J2) flight = 0;
        state = FREE;
    }
    if (previous != target) {
        release = previous;
        previous = target;
        control_set_ready(false);
        flight = 0;
        *pending = (mouse_pending_t){0};
        scale.remainder[0] = scale.remainder[1] = 0;
    }
    const bool j1 = tud_mounted() && !tud_suspended();
    if (!j1) {
        if (j1_active) telemetry_finish(TARGET_J1, false);
        j1_active = false;
        if (flight == TARGET_J1) flight = 0;
    }
    if (release) {
        static const uint8_t idle[8];
        if (!(release == TARGET_J1 ? j1 : online) || send_mouse(release, instance, idle)) release = 0;
    }
    bool ready = target == TARGET_J1 ? j1 : online;
    control_set_ready(ready);
    if (!ready) {
        *pending = (mouse_pending_t){0};
        return;
    }
    if (target == TARGET_J1 ? (j1_active || !tud_hid_n_ready(instance)) : state != FREE) return;

    bool draining = mouse_scale_pending(&scale);
    uint16_t factor;
    while (!draining && control_apply_scale(&factor)) mouse_scale_set(&scale, factor);
    // This runs on every pass of the main loop: find out first whether any of
    // the three sources has something to send, and build the report only then.
    uint8_t physical[9], input[9], output[9], remainder[9];
    mouse_report_idle(control_buttons(), input);
    bool software = control_prepare(input);
    velocity_t *velocity = control_velocity();
    bool correction = velocity_pending(velocity, time_us_32());
    if (!draining && !mouse_pending_has(pending) && !software && !correction) return;
    const uint32_t started = prof_begin();
    uint8_t boot[5] = {pending->sent_buttons};
    if (!draining) mouse_pending_peek(pending, boot);
    mouse_report_idle(boot[0], physical);
    physical[3] = boot[1];
    physical[4] = (int8_t)boot[1] < 0 ? 255 : 0;
    physical[5] = boot[2];
    physical[6] = (int8_t)boot[2] < 0 ? 255 : 0;
    physical[7] = boot[3];
    mouse_scale_t next;
    mouse_scale_prepare(&scale, physical, physical, &next);
    mouse_report_merge(physical, input, output, remainder);
    if (correction) velocity_add(velocity, output);
    const bool sent = send_mouse(target, instance, output + 1);
    prof_end(PROF_FORWARD_SEND, started);
    if (!sent) return;
    if (target == TARGET_J1) prof_phase(PROF_PHASE_ARM);
    telemetry_stage(target, physical, output, control_motion_id(software, correction));
    mouse_pending_commit(pending, boot);
    scale = next;
    if (software) {
        control_submitted(remainder);
        flight = target;
    }
    if (correction) velocity_submitted(velocity);
}
