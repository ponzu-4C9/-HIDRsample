// Brings the input ports back when the hub behind them stops answering.
//
// Seen on this board: the CH334F hub reported a change and then, together with
// both devices behind it, answered nothing any more. TinyUSB's hub driver does
// not survive that: when a request to the hub fails, or when reading the hub's
// status endpoint fails, it returns without asking the hub again. From then on
// no plug or unplug is noticed, the keyboard and mouse stay "connected" with
// every read failing, and only a restart of the board helped.
//
// The fix is to reset the hub chip with its reset pin. The host sees the hub
// disconnect, removes everything behind it (keys and buttons are released on
// the PC), and enumerates the hub and the devices again when the pin is let
// go. The PC keeps its connection to the board the whole time.
//
// Three things ask for the reset:
//   1. a request to the hub that failed after all retries (hub_debounce.c);
//   2. a failed read of the hub's status endpoint (wrapper below, linked with
//      --wrap=hub_xfer_cb);
//   3. a keyboard or mouse whose reads fail without a pause for 1.5 s. An
//      unplugged device is removed long before that, so this means the device
//      is silent while the hub has reported nothing.
// A fourth is the serial command "hubreset".
//
// Resets that follow each other within five minutes wait longer each time
// (3 s, 6 s, ... 60 s), so a device that cannot be recovered does not keep the
// other one from working.
#include "pico/stdlib.h"
#include "tusb.h"
#include "hub_recover.h"
#include "pins.h"
#include "shared.h"
#include "usb_core.h"

enum {
    RESET_HOLD_MS = 100,          // hub held in reset: long enough for the host to see the disconnect
    GAP_FIRST_MS = 3000,          // time for the hub and two devices to enumerate again
    GAP_LAST_MS = 60000,
    QUIET_MS = 300000,            // a reset this long after the previous one starts at GAP_FIRST_MS again
    INPUT_PAUSE_US = 50000,       // failed reads further apart than this are separate incidents
    INPUT_SILENT_US = 1500000,
};

volatile uint32_t hub_recover_busy;
volatile uint32_t hub_recover_count;

static unsigned pending;          // reason of the reset that is waiting, 0 = none
static uint32_t pending_mv[4];    // the rails when it was asked for: J1, J2, 5V_SYS, lowest 5V_SYS sample
static bool holding;              // the reset pin is active
static uint32_t release_ms, not_before_ms, last_reset_ms, gap_ms = GAP_FIRST_MS;
static struct {
    bool failing;
    uint32_t first_us, last_us;
} input[CFG_TUH_HID];

static const char *reason_text(unsigned reason) {
    switch (reason) {
    case HUB_RECOVER_REQUEST: return "hub request failed";
    case HUB_RECOVER_STATUS: return "hub status read failed";
    case HUB_RECOVER_INPUT: return "input device silent";
    default: return "command";
    }
}

void hub_recover_request(unsigned reason) {
    if (pending || holding) return; // one at a time; failures during the reset belong to it
    pending = reason;
    pending_mv[0] = core0.vbus_hid_mv;
    pending_mv[1] = core0.vbus_ctrl_mv;
    pending_mv[2] = core0.sys_5v_mv;
    pending_mv[3] = core0.sys_5v_low_mv;
    hub_recover_busy = 1;
}

void hub_recover_input(uint8_t instance, bool ok) {
    if (instance >= CFG_TUH_HID) return;
    if (ok) {
        input[instance].failing = false;
        return;
    }
    const uint32_t now = time_us_32();
    if (!input[instance].failing || now - input[instance].last_us > INPUT_PAUSE_US) {
        input[instance].failing = true;
        input[instance].first_us = now;
    }
    input[instance].last_us = now;
    if (now - input[instance].first_us >= INPUT_SILENT_US) {
        input[instance].failing = false;
        hub_recover_request(HUB_RECOVER_INPUT);
    }
}

void hub_recover_task(uint32_t now_ms) {
    if (holding) {
        if ((int32_t)(now_ms - release_ms) < 0) return;
        gpio_put(PIN_HUB_RESET_ASSERT, 0);
        holding = false;
        not_before_ms = now_ms + gap_ms;
        hub_recover_busy = pending != 0;
        return;
    }
    if (!pending) {
        hub_recover_busy = 0;
        return;
    }
    if (hub_recover_count && (int32_t)(now_ms - not_before_ms) < 0) return;
    if (hub_recover_count && now_ms - last_reset_ms < QUIET_MS) {
        gap_ms = gap_ms * 2 > GAP_LAST_MS ? GAP_LAST_MS : gap_ms * 2;
    } else {
        gap_ms = GAP_FIRST_MS;
    }
    last_reset_ms = now_ms;
    ++hub_recover_count;
    con_printf("HUB reset %lu: %s. vbus_hid=%lu vbus_ctrl=%lu 5v=%lu 5v_low=%lu when noticed\r\n",
               (unsigned long)hub_recover_count, reason_text(pending), (unsigned long)pending_mv[0],
               (unsigned long)pending_mv[1], (unsigned long)pending_mv[2], (unsigned long)pending_mv[3]);
    pending = 0;
    for (unsigned n = 0; n < CFG_TUH_HID; ++n) input[n].failing = false;
    gpio_put(PIN_HUB_RESET_ASSERT, 1);
    holding = true;
    release_ms = now_ms + RESET_HOLD_MS;
}

// TinyUSB's hub driver stops reading the status endpoint when one read fails.
bool __real_hub_xfer_cb(uint8_t dev_addr, uint8_t ep_addr, xfer_result_t result, uint32_t xferred_bytes);

bool __wrap_hub_xfer_cb(uint8_t dev_addr, uint8_t ep_addr, xfer_result_t result, uint32_t xferred_bytes) {
    if (result != XFER_RESULT_SUCCESS) {
        hub_recover_request(HUB_RECOVER_STATUS);
        return false;
    }
    return __real_hub_xfer_cb(dev_addr, ep_addr, result, xferred_bytes);
}
