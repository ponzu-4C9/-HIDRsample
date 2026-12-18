// Gate D test firmware for board HID_spf V2: three USB roles on one RP2040.
//
//   J1 "HID"  : RP2040 native USB device (TinyUSB)      core 1
//   IN 1/IN 2 : USB host on PIO0, behind the hub        core 1
//   J2 "CTRL" : USB device on PIO1 (j2_device.c)        core 0  <- this file
//
// Core 0 does nothing that keeps interrupts disabled for long: no SDK locks,
// no alarms, no printf to a device. It runs the J2 task, measures the three
// 5 V rails, reads the key switch (SW3) and drives the LEDs.
//
// SW3 moves the keyboard and mouse input from one PC port to the other.
// LEDs: green 1 = input goes to J1, green 2 = input goes to J2,
//       red = short flash every second; fast blinking while J2 is attached but
//       not configured; steady when J2 could not be set up.
#include <string.h>
#include "hardware/adc.h"
#include "hardware/clocks.h"
#include "hardware/watchdog.h"
#include "pico/bootrom.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "j2_descriptors.h"
#include "j2_device.h"
#include "pins.h"
#include "shared.h"
#ifdef MOUSE_V2
#include "v2.h"
#endif
#include "usb_core.h"

enum {
    SYSTEM_CLOCK_KHZ = 120000, // a multiple of 12 MHz, as PIO USB needs
    KEY_DEBOUNCE_MS = 10,
    VBUS_ATTACH_MV = 4000,     // J2 5 V above this for VBUS_SETTLE_MS: attach
    VBUS_DETACH_MV = 3500,     // below this: detach
    VBUS_SETTLE_MS = 100,
    SETUP_TRACE_LIMIT = 48,    // control requests logged after each bus reset
    ACTION_DELAY_MS = 100,     // let the status stage of a command finish first
};
enum { ACTION_NONE, ACTION_BOOTSEL, ACTION_MODE };

// --- start-up mode, kept across a restart ---------------------------------
static uint32_t build_tag(void) {
    // Differs between builds, so a newly written firmware starts in its default mode.
    static const char stamp[] = __DATE__ __TIME__;
    uint32_t hash = 0x47443244u;
    for (unsigned n = 0; n < sizeof(stamp) - 1; ++n) hash = hash * 33u + (uint8_t)stamp[n];
    return hash;
}

void mode_store(uint32_t mode) {
    watchdog_hw->scratch[0] = build_tag();
    watchdog_hw->scratch[1] = mode;
}

static uint32_t mode_load(void) {
    const uint32_t mode = watchdog_hw->scratch[1];
    if (watchdog_hw->scratch[0] == build_tag() && mode >= 1 && mode <= MODE_ALL) return mode;
    return MODE_ALL;
}

// --- J2 callbacks -----------------------------------------------------------
static unsigned pending_action, pending_argument, pending_ms;
static uint32_t traced_setups, traced_resets;

// Command through the vendor interface of J2: 'G' 'D' <command> <argument>.
void j2_vendor_command_cb(const uint8_t *data, unsigned len) {
    ++core0.j2_vendor_commands;
    if (len < 4 || data[0] != 'G' || data[1] != 'D') return;
    switch (data[2]) {
    case 'B': pending_action = ACTION_BOOTSEL; pending_ms = ACTION_DELAY_MS; break;
    case 'M':
        if (data[3] >= 1 && data[3] <= MODE_ALL) {
            pending_action = ACTION_MODE; pending_argument = data[3]; pending_ms = ACTION_DELAY_MS;
        }
        break;
    case 'T': if (data[3] == TARGET_J1 || data[3] == TARGET_J2) core0.target = data[3]; break;
    case 'R': j2_stats_reset(); break;
    default: break;
    }
}

void j2_keyboard_leds_cb(uint8_t leds) { (void)leds; }

void j2_setup_trace_cb(const uint8_t s[8], int result) {
    if (j2_stats.bus_resets != traced_resets) {
        traced_resets = j2_stats.bus_resets;
        traced_setups = 0;
        log0_printf("J2 bus reset %lu\r\n", (unsigned long)traced_resets);
    }
    if (traced_setups >= SETUP_TRACE_LIMIT) return;
    ++traced_setups;
    log0_printf("J2 SETUP %02X %02X %02X%02X %02X%02X %02X%02X -> %d\r\n", s[0], s[1], s[3], s[2], s[5], s[4],
                s[7], s[6], result);
}

// --- input for J2 -----------------------------------------------------------
enum { KEYBOARD_QUEUE = 16 }; // power of two
static uint8_t keyboard_queue[KEYBOARD_QUEUE][8];
static uint32_t keyboard_head, keyboard_tail;
static mouse_pending_t j2_mouse;
static uint32_t last_target = TARGET_J1;

static void keyboard_put(const uint8_t report[8]) {
    if (keyboard_head - keyboard_tail >= KEYBOARD_QUEUE) ++keyboard_tail; // drop the oldest state
    memcpy(keyboard_queue[keyboard_head++ % KEYBOARD_QUEUE], report, 8);
}

static void j2_forward(void) {
    input_event_t event;
    while (events_take(&event)) {
        ++core0.j2_events_taken;
        if (event.kind == EVENT_KEYBOARD) keyboard_put(event.data);
        else mouse_pending_add(&j2_mouse, event.data[0], (int8_t)event.data[1], (int8_t)event.data[2], (int8_t)event.data[3]);
    }
    const uint32_t target = core0.target;
    if (target != last_target) {
        // Input moves to the other PC: release everything on the one it leaves.
        if (last_target == TARGET_J2) {
            static const uint8_t released[8];
            keyboard_put(released);
            j2_mouse.buttons = 0;
        }
        last_target = target;
    }
#ifdef MOUSE_V2
    v2_j2_task();
#endif
    if (!j2_configured()) {
        keyboard_tail = keyboard_head;
        j2_mouse = (mouse_pending_t){0};
        return;
    }
    if (keyboard_tail != keyboard_head &&
        j2_report(J2_EP_KEYBOARD, keyboard_queue[keyboard_tail % KEYBOARD_QUEUE], J2_KEYBOARD_REPORT_SIZE)) {
        ++keyboard_tail;
        ++core0.j2_keyboard_sent;
    }
#ifndef MOUSE_V2
    if (mouse_pending_has(&j2_mouse) && !j2_report_busy(J2_EP_MOUSE)) {
        uint8_t report[J2_MOUSE_REPORT_SIZE];
        mouse_pending_peek(&j2_mouse, report);
        if (j2_report(J2_EP_MOUSE, report, sizeof(report))) {
            mouse_pending_commit(&j2_mouse, report);
            core0.j2_mouse_dx += (int8_t)report[1];
            core0.j2_mouse_dy += (int8_t)report[2];
            ++core0.j2_mouse_sent;
        }
    }
#endif
}

static void put16(uint8_t *at, uint32_t value) {
    if (value > 0xffff) value = 0xffff;
    at[0] = (uint8_t)value; at[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *at, uint32_t value) {
    at[0] = (uint8_t)value; at[1] = (uint8_t)(value >> 8); at[2] = (uint8_t)(value >> 16); at[3] = (uint8_t)(value >> 24);
}

// Numbered test report on the vendor interface, sent whenever the host has
// taken the previous one (every frame, 1000 per second). The number is the
// count of reports the host has acknowledged, so the PC must see 0, 1, 2, ...
// without a gap or a repeat.
static void vendor_report(uint32_t now_ms) {
    if (j2_report_busy(J2_EP_VENDOR)) return;
    uint8_t r[J2_VENDOR_REPORT_SIZE] = {'G', 'D', '2', 1};
    put32(r + 4, j2_reports_sent(J2_EP_VENDOR));
    put32(r + 8, now_ms);
    put32(r + 12, j2_stats.sof);
    put16(r + 16, j2_stats.in_noack);
    put16(r + 18, j2_stats.rx_fail);
    put16(r + 20, j2_stats.late_entry);
    put16(r + 22, j2_stats.garbage);
    put16(r + 24, j2_stats.bus_resets);
    put16(r + 26, j2_stats.setup);
    put16(r + 28, j2_stats.ctrl_aborted);
    r[30] = (uint8_t)(core0.mode | core0.target << 4);
    r[31] = (uint8_t)j2_stats.tx_timeout;
    j2_report(J2_EP_VENDOR, r, sizeof(r));
}

// --- once per millisecond ---------------------------------------------------
static bool attach_allowed = true;
static uint32_t vbus_present_ms;
static bool key_state;
static unsigned key_count;

static uint32_t adc_millivolts(unsigned channel) {
    adc_select_input(channel);
    // 10k/15k divider: pin = 0.6 x rail. raw * 3300/4096 / 0.6 = raw * 1.3428
    return ((uint32_t)adc_read() * 22000u) >> 14;
}

static void filter(volatile uint32_t *value, uint32_t sample) {
    *value = *value ? (*value * 7 + sample + 4) >> 3 : sample;
}

static void tick(uint32_t now_ms) {
    // One rail per millisecond.
    static unsigned rail;
    rail = rail == 2 ? 0 : rail + 1;
    switch (rail) {
    case 0: filter(&core0.vbus_hid_mv, adc_millivolts(0)); break;
    case 1: filter(&core0.vbus_ctrl_mv, adc_millivolts(1)); break;
    default: filter(&core0.sys_5v_mv, adc_millivolts(2)); break;
    }

    // J2: pull D+ up only while the J2 connector has 5 V.
    if (core0.mode & MODE_J2) {
        const uint32_t vbus = core0.vbus_ctrl_mv;
        if (vbus > VBUS_ATTACH_MV) { if (vbus_present_ms < VBUS_SETTLE_MS) ++vbus_present_ms; }
        else if (vbus < VBUS_DETACH_MV) vbus_present_ms = 0;
        if (!attach_allowed || !vbus_present_ms) j2_attach(false);
        else if (vbus_present_ms >= VBUS_SETTLE_MS) j2_attach(true);
    }

    // SW3: pressed = low. A press that lasts KEY_DEBOUNCE_MS switches the target.
    const bool pressed = !gpio_get(PIN_KEY_SW_N);
    if (pressed == key_state) key_count = 0;
    else if (++key_count >= KEY_DEBOUNCE_MS) {
        key_state = pressed;
        key_count = 0;
        if (pressed) {
            ++core0.key_presses;
            core0.target = core0.target == TARGET_J1 ? TARGET_J2 : TARGET_J1;
        }
    }

    gpio_put(PIN_LED_GREEN1, core0.target == TARGET_J1);
    gpio_put(PIN_LED_GREEN2, core0.target == TARGET_J2);
    bool red = (now_ms & 1023) < 30;
    if (core0.mode & MODE_J2) {
        if (j2_attached() && !j2_configured()) red = now_ms & 128;
    }
    gpio_put(PIN_LED_RED, red);

    if (pending_action && pending_ms && !--pending_ms) {
        if (pending_action == ACTION_BOOTSEL) {
            j2_attach(false);
            reset_usb_boot(0, 0);
        } else {
            mode_store(pending_argument);
            j2_attach(false);
            watchdog_reboot(0, 0, 20);
            for (;;) tight_loop_contents();
        }
    }
}

static void requests(void) {
    if (request.target) { core0.target = request.target; request.target = 0; }
    if (request.attach) { attach_allowed = request.attach == 2; request.attach = 0; }
    if (request.stats_reset) { j2_stats_reset(); core0.loop_max_us = 0; request.stats_reset = 0; }
}

static void board_init(void) {
    // Hub held in reset until the USB host is running.
    gpio_init(PIN_HUB_RESET_ASSERT);
    gpio_put(PIN_HUB_RESET_ASSERT, 1);
    gpio_set_dir(PIN_HUB_RESET_ASSERT, GPIO_OUT);
    const uint leds[] = {PIN_LED_RED, PIN_LED_GREEN1, PIN_LED_GREEN2};
    for (unsigned n = 0; n < 3; ++n) {
        gpio_init(leds[n]);
        gpio_put(leds[n], 0);
        gpio_set_dir(leds[n], GPIO_OUT);
    }
    const uint inputs[] = {PIN_HUB_PWREN_N, PIN_USB_OC_N, PIN_EXT_SW_N};
    for (unsigned n = 0; n < 3; ++n) {
        gpio_init(inputs[n]);
        gpio_set_dir(inputs[n], GPIO_IN);
        gpio_disable_pulls(inputs[n]);
    }
    gpio_init(PIN_KEY_SW_N);
    gpio_set_dir(PIN_KEY_SW_N, GPIO_IN);
    gpio_pull_up(PIN_KEY_SW_N);
    set_sys_clock_khz(SYSTEM_CLOCK_KHZ, true);
    adc_init();
    adc_gpio_init(PIN_ADC_VBUS_HID);
    adc_gpio_init(PIN_ADC_VBUS_CTRL);
    adc_gpio_init(PIN_ADC_5V_SYS);
}

int main(void) {
    board_init();
    core0.mode = mode_load();
    core0.target = TARGET_J1;
    // J2 first: it prepares the handshake packets that the host role will use too.
    if (core0.mode & MODE_J2) j2_init();
    // Core 1 runs TinyUSB and the log formatting: give it more than the default 2 KB.
    static uint32_t core1_stack[8192 / sizeof(uint32_t)];
    multicore_launch_core1_with_stack(usb_core_main, core1_stack, sizeof(core1_stack));

    uint32_t now_ms = 0;
    uint32_t next_tick_us = time_us_32() + 1000;
    uint32_t loop_started = time_us_32();
    for (;;) {
        j2_task();
        j2_forward();
        vendor_report(now_ms);
        requests();
        const uint32_t now_us = time_us_32();
        if ((int32_t)(now_us - next_tick_us) >= 0) {
            next_tick_us += 1000;
            tick(++now_ms);
        }
        const uint32_t elapsed = now_us - loop_started;
        loop_started = now_us;
        if (elapsed > core0.loop_max_us) core0.loop_max_us = elapsed;
    }
}
