// Sample firmware "relay" for HID_spf V2: a keyboard or mouse on port 3 or 4 (J3/J4) reaches
// the PC on port 1 (J1) unchanged. Start a new firmware from this file: change the reports in
// on_keyboard() / on_mouse() to remap keys and buttons.
//
//   core 1: TinyUSB. Device on port 1 (built-in USB) and host on ports 3/4 (PIO USB on
//           GPIO16/17 behind the hub). The factory firmware runs both on core 1 as well.
//   core 0: start-up, then the green LED and the keyboard switch (SW3).
//
// Serial port of port 1 (open it with DTR on): "status" prints what the firmware has seen, so the
// firmware can be checked from the PC before the user is asked to try it; "bootsel" puts the
// board into write mode. Keep both commands in any firmware made from this one.
#include <stdio.h>
#include <string.h>
#include "hardware/clocks.h"
#include "pico/bootrom.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "pio_usb.h"
#include "tusb.h"

enum {
    SYSTEM_CLOCK_KHZ = 120000, // PIO USB needs a multiple of 12 MHz
    PIN_HUB_RESET_ASSERT = 7,  // high = hub held in reset
    PIN_KEY_SWITCH = 9,        // SW3 "keyboard switch", low = pressed
    PIN_PIO_DP = 16,           // hub upstream D+ (D- is GPIO17)
    PIN_LED_RED = 18,
    PIN_LED_GREEN = 19,
};
enum { HID_KEYBOARD = 0, HID_MOUSE = 1 }; // device instances on port 1 (usb_descriptors.c)

// ---------------------------------------------------------------------------
// Input -> port 1
// ---------------------------------------------------------------------------
// Keyboard reports wait in a queue; mouse movement is added up until the PC takes it.
enum { KEYBOARD_QUEUE = 16 }; // power of two
static uint8_t keyboard_queue[KEYBOARD_QUEUE][8];
static uint32_t keyboard_head, keyboard_tail;
static struct { uint8_t buttons, sent_buttons; int dx, dy, wheel; } mouse;

// Counters for the "status" command.
static struct {
    uint32_t keyboards, mice;              // boot keyboards and mice plugged in now
    uint32_t keyboard_in, mouse_in;        // reports received from them
    uint32_t keyboard_out, mouse_out;      // reports sent to the PC on port 1
} count;

// One line to the serial port of port 1, if a program has it open.
static void log_line(const char *text) {
    if (!tud_cdc_connected()) return;
    tud_cdc_write_str(text);
    tud_cdc_write_str("\r\n");
    tud_cdc_write_flush();
}

static void send_keyboard(const uint8_t report[8]) {
    if (keyboard_head - keyboard_tail >= KEYBOARD_QUEUE) ++keyboard_tail; // drop the oldest
    memcpy(keyboard_queue[keyboard_head++ % KEYBOARD_QUEUE], report, 8);
}

static void send_mouse(uint8_t buttons, int dx, int dy, int wheel) {
    mouse.buttons = buttons;
    mouse.dx += dx;
    mouse.dy += dy;
    mouse.wheel += wheel;
}

// Boot keyboard report: [0] modifier bits (Ctrl, Shift, Alt, GUI; left and right),
// [1] reserved, [2..7] up to six pressed key codes (HID usage IDs, e.g. 0x04 = A).
static void on_keyboard(const uint8_t report[8]) {
    send_keyboard(report);
}

// Boot mouse report: buttons (bit 0 left, 1 right, 2 middle, 3 back, 4 forward), X, Y, wheel.
static void on_mouse(uint8_t buttons, int dx, int dy, int wheel) {
    send_mouse(buttons, dx, dy, wheel);
}

static int8_t clamp8(int value) { return (int8_t)(value > 127 ? 127 : value < -127 ? -127 : value); }

// Send what is waiting, as fast as the PC takes it.
static void forward(void) {
    if (!tud_mounted() || tud_suspended()) {
        keyboard_tail = keyboard_head;
        memset(&mouse, 0, sizeof(mouse));
        return;
    }
    if (keyboard_tail != keyboard_head && tud_hid_n_ready(HID_KEYBOARD) &&
        tud_hid_n_report(HID_KEYBOARD, 0, keyboard_queue[keyboard_tail % KEYBOARD_QUEUE], 8)) {
        ++keyboard_tail;
        ++count.keyboard_out;
    }
    const bool pending = mouse.buttons != mouse.sent_buttons || mouse.dx || mouse.dy || mouse.wheel;
    if (pending && tud_hid_n_ready(HID_MOUSE)) {
        const int8_t x = clamp8(mouse.dx), y = clamp8(mouse.dy), w = clamp8(mouse.wheel);
        const uint8_t report[5] = {mouse.buttons, (uint8_t)x, (uint8_t)y, (uint8_t)w, 0};
        if (tud_hid_n_report(HID_MOUSE, 0, report, sizeof(report))) {
            mouse.sent_buttons = mouse.buttons;
            mouse.dx -= x;
            mouse.dy -= y;
            mouse.wheel -= w;
            ++count.mouse_out;
        }
    }
}

// --- TinyUSB host callbacks (ports 3/4) ---
void tuh_hid_mount_cb(uint8_t address, uint8_t instance, const uint8_t *descriptor, uint16_t length) {
    (void)descriptor; (void)length;
    // TinyUSB switches keyboards and mice to the boot protocol, whose reports have a fixed
    // layout (see on_keyboard / on_mouse). Other HID interfaces are left alone.
    const uint8_t protocol = tuh_hid_interface_protocol(address, instance);
    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(address, &vid, &pid);
    char line[64];
    snprintf(line, sizeof(line), "mounted %04X:%04X %s", vid, pid,
             protocol == HID_ITF_PROTOCOL_KEYBOARD ? "keyboard" : protocol == HID_ITF_PROTOCOL_MOUSE ? "mouse" : "other");
    log_line(line);
    if (protocol == HID_ITF_PROTOCOL_KEYBOARD) ++count.keyboards;
    if (protocol == HID_ITF_PROTOCOL_MOUSE) ++count.mice;
    if (protocol == HID_ITF_PROTOCOL_KEYBOARD || protocol == HID_ITF_PROTOCOL_MOUSE)
        tuh_hid_receive_report(address, instance);
}

void tuh_hid_umount_cb(uint8_t address, uint8_t instance) {
    const uint8_t protocol = tuh_hid_interface_protocol(address, instance);
    if (protocol == HID_ITF_PROTOCOL_KEYBOARD && count.keyboards) --count.keyboards;
    if (protocol == HID_ITF_PROTOCOL_MOUSE && count.mice) --count.mice;
    log_line("unplugged");
    static const uint8_t released[8];
    send_keyboard(released); // nothing may stay pressed after a device is unplugged
    send_mouse(0, 0, 0, 0);
}

void tuh_hid_report_received_cb(uint8_t address, uint8_t instance, const uint8_t *report, uint16_t length) {
    const uint8_t protocol = tuh_hid_interface_protocol(address, instance);
    if (protocol == HID_ITF_PROTOCOL_KEYBOARD && length >= 8) {
        ++count.keyboard_in;
        on_keyboard(report);
    } else if (protocol == HID_ITF_PROTOCOL_MOUSE && length >= 3) {
        ++count.mouse_in;
        on_mouse(report[0], (int8_t)report[1], (int8_t)report[2], length >= 4 ? (int8_t)report[3] : 0);
    }
    tuh_hid_receive_report(address, instance); // ask for the next report, every time
}

// --- TinyUSB device callbacks (port 1) ---
uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t type, uint8_t *buffer,
                               uint16_t length) {
    (void)instance; (void)report_id; (void)type; (void)buffer; (void)length;
    return 0;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t type, const uint8_t *buffer,
                           uint16_t length) {
    (void)instance; (void)report_id; (void)type; (void)buffer; (void)length; // keyboard LEDs: ignored
}

// ---------------------------------------------------------------------------
// Serial port of port 1: "status", "bootsel" = write mode (RPI-RP2 drive), "ping" = "pong relay"
// ---------------------------------------------------------------------------
static void enter_write_mode(void) {
    tud_disconnect();
    gpio_put(PIN_HUB_RESET_ASSERT, 1);
    busy_wait_ms(50);
    reset_usb_boot(0, 0);
}

static void command(const char *line) {
    if (!strcmp(line, "bootsel")) {
        enter_write_mode();
    } else if (!strcmp(line, "ping")) {
        log_line("pong relay");
    } else if (!strcmp(line, "status")) {
        // pc=1: the PC on port 1 has set the board up. keyboards/mice: plugged into 3 or 4 now.
        // in = reports from them, out = reports sent to the PC.
        char text[160];
        snprintf(text, sizeof(text),
                 "status pc=%u keyboards=%lu mice=%lu keyboard_in=%lu keyboard_out=%lu mouse_in=%lu mouse_out=%lu",
                 tud_mounted(), (unsigned long)count.keyboards, (unsigned long)count.mice,
                 (unsigned long)count.keyboard_in, (unsigned long)count.keyboard_out,
                 (unsigned long)count.mouse_in, (unsigned long)count.mouse_out);
        log_line(text);
    }
}

static void console_poll(void) {
    static char line[32];
    static unsigned used;
    while (tud_cdc_available()) {
        const int c = tud_cdc_read_char();
        if (c < 0) break;
        if (c == '\r' || c == '\n') {
            line[used] = 0;
            used = 0;
            command(line);
        } else if (used < sizeof(line) - 1) {
            line[used++] = (char)c;
        }
    }
}

// ---------------------------------------------------------------------------
// Start-up
// ---------------------------------------------------------------------------
static void core1_main(void) {
    tud_init(0); // port 1 (built-in USB)
    pio_usb_configuration_t config = PIO_USB_DEFAULT_CONFIG; // PIO0, DMA channel 0
    config.pin_dp = PIN_PIO_DP;
    config.pinout = PIO_USB_PINOUT_DPDM; // D- is the pin after D+
    tuh_configure(1, TUH_CFGID_RPI_PIO_USB_CONFIGURATION, &config);
    tuh_init(1); // its 1 ms frame timer runs on this core
    busy_wait_ms(20);
    gpio_put(PIN_HUB_RESET_ASSERT, 0); // let the hub run only once the host is ready
    for (;;) {
        tud_task();
        tuh_task();
        forward();
        console_poll();
    }
}

int main(void) {
    gpio_init(PIN_HUB_RESET_ASSERT);
    gpio_put(PIN_HUB_RESET_ASSERT, 1);
    gpio_set_dir(PIN_HUB_RESET_ASSERT, GPIO_OUT);
    gpio_init(PIN_LED_RED);
    gpio_set_dir(PIN_LED_RED, GPIO_OUT);
    gpio_init(PIN_LED_GREEN);
    gpio_set_dir(PIN_LED_GREEN, GPIO_OUT);
    gpio_init(PIN_KEY_SWITCH);
    gpio_set_dir(PIN_KEY_SWITCH, GPIO_IN);
    gpio_pull_up(PIN_KEY_SWITCH);
    set_sys_clock_khz(SYSTEM_CLOCK_KHZ, true);

    static uint32_t core1_stack[8192 / sizeof(uint32_t)];
    multicore_launch_core1_with_stack(core1_main, core1_stack, sizeof(core1_stack));

    for (;;) {
        // Green = running. Red while the keyboard switch (SW3) is held, as an example input.
        gpio_put(PIN_LED_GREEN, 1);
        gpio_put(PIN_LED_RED, !gpio_get(PIN_KEY_SWITCH));
        sleep_ms(10);
    }
}
