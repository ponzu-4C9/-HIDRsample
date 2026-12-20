// Core 1: everything TinyUSB.
//
//   J1 (native USB device): serial port for log and commands, keyboard, mouse
//   input ports (PIO USB host on PIO0, behind the CH334F hub): keyboards and
//   mice in boot protocol
//
// Input from the keyboards and mice goes to J1 from here, or through a ring to
// core 0, which sends it out of J2. core0.target says which.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hardware/watchdog.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "pio_usb.h"
#include "pio_usb_diag.h"
#include "tusb.h"
#include "hub_debounce.h"
#include "hub_recover.h"
#include "j2_device.h"
#include "pins.h"
#include "shared.h"
#ifdef MOUSE_V2
#include "v2.h"
#include "telemetry.h"
#endif
#include "usb_core.h"
#include "prof.h"
#ifdef V2_SELFTEST
void selftest_start(uint32_t steps, uint32_t seed);
void selftest_poll(unsigned count);
#endif

enum { J1_HID_KEYBOARD = 0, J1_HID_MOUSE = 1 };
enum { STATUS_PERIOD_MS = 1000, RAW_DUMP_AT_MOUNT = 6 };

// ---------------------------------------------------------------------------
// Log output to the J1 serial port
// ---------------------------------------------------------------------------
enum { OUT_SIZE = 16384 }; // power of two; the oldest text is overwritten
static char out_text[OUT_SIZE];
static uint32_t out_head, out_tail;

static void out_write(const char *text, unsigned length) {
    for (unsigned n = 0; n < length; ++n) out_text[out_head++ % OUT_SIZE] = text[n];
    if (out_head - out_tail > OUT_SIZE) out_tail = out_head - OUT_SIZE;
}

void con_printf(const char *format, ...) {
    char line[320];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length <= 0) return;
    if (length >= (int)sizeof(line)) length = sizeof(line) - 1;
    out_write(line, (unsigned)length);
}

#ifdef V2_PROFILE
// ---------------------------------------------------------------------------
// Measurements ("prof" command)
// ---------------------------------------------------------------------------
#include "hardware/clocks.h"
#include "hardware/structs/usb.h"
prof_slot_t prof_slots[PROF_COUNT];
#define PROF_NAME(name) #name,
static const char *const prof_names[PROF_COUNT] = {PROF_SECTIONS(PROF_NAME)};
static const char *const prof_hist_names[] = {"phase_rx", "phase_reply", "phase_hid", "phase_arm", "turnaround", "fetch"};
enum { PROF_BUCKETS = 16, PROF_HIST_TURN = PROF_PHASE_COUNT, PROF_HIST_FETCH, PROF_HISTS };
// Bucket width as a shift: 64 us for the position in the frame and for the
// time the PC takes to fetch a reply, 16 us for request-to-reply.
static const uint8_t prof_hist_shift[PROF_HISTS] = {6, 6, 6, 6, 4, 6};
static uint32_t prof_hist[PROF_HISTS][PROF_BUCKETS];
static uint32_t prof_sof_us, prof_sof_frame, prof_rx_us, prof_tx_us;
static bool prof_rx_open, prof_tx_open;

static void prof_hist_add(unsigned which, uint32_t us) {
    unsigned bucket = us >> prof_hist_shift[which];
    if (bucket >= PROF_BUCKETS) bucket = PROF_BUCKETS - 1;
    ++prof_hist[which][bucket];
}

void prof_phase(unsigned which) { prof_hist_add(which, time_us_32() - prof_sof_us); }

static void prof_sof_poll(void) {
    const uint32_t frame = usb_hw->sof_rd;
    if (frame != prof_sof_frame) {
        prof_sof_frame = frame;
        prof_sof_us = time_us_32();
    }
}

void tud_cdc_tx_complete_cb(uint8_t interface) {
    (void)interface;
    if (!prof_tx_open) return;
    prof_tx_open = false;
    prof_hist_add(PROF_HIST_FETCH, time_us_32() - prof_tx_us);
    prof_phase(PROF_PHASE_REPLY);
}

static void prof_print(void) {
    con_printf("PROF cycles at %lu kHz: name count avg min max\r\n", (unsigned long)(clock_get_hz(clk_sys) / 1000));
    for (unsigned n = 0; n < PROF_COUNT; ++n) {
        const prof_slot_t s = prof_slots[n];
        con_printf("PROF %-13s %10lu %7lu %7lu %7lu\r\n", prof_names[n], (unsigned long)s.count,
                   (unsigned long)(s.count ? s.sum / s.count : 0), (unsigned long)s.min, (unsigned long)s.max);
    }
    for (unsigned n = 0; n < PROF_HISTS; ++n) {
        con_printf("PROFH %-11s %3u us:", prof_hist_names[n], 1u << prof_hist_shift[n]);
        for (unsigned k = 0; k < PROF_BUCKETS; ++k) con_printf(" %lu", (unsigned long)prof_hist[n][k]);
        con_printf("\r\n");
    }
    memset(prof_slots, 0, sizeof(prof_slots));
    memset(prof_hist, 0, sizeof(prof_hist));
}
#endif

static void out_flush(void) {
    // Text from core 0 joins the same stream.
    char text[128];
    unsigned taken;
    while ((taken = log0_take(text, sizeof(text))) != 0) out_write(text, taken);
    if (!tud_cdc_connected()) return; // keep it until somebody listens
    // Most passes have nothing to send. `flush_owed`: the serial port still
    // holds bytes that it could not start sending on an earlier pass.
    static bool flush_owed;
#ifdef MOUSE_V2
    const bool replied = v2_replies();
#else
    const bool replied = false;
#endif
    if (!replied && out_tail == out_head && !flush_owed) return;
    while (out_tail != out_head) {
        const uint32_t room = tud_cdc_write_available();
        if (!room) break;
        const uint32_t offset = out_tail % OUT_SIZE;
        uint32_t chunk = out_head - out_tail;
        if (chunk > OUT_SIZE - offset) chunk = OUT_SIZE - offset;
        if (chunk > room) chunk = room;
        tud_cdc_write(out_text + offset, chunk);
        out_tail += chunk;
    }
    // A packet that is already on its way sends the rest when it completes.
    flush_owed = !tud_cdc_write_flush() && tud_cdc_write_available() < CFG_TUD_CDC_TX_BUFSIZE;
#ifdef V2_PROFILE
    if (replied && prof_rx_open) {
        prof_rx_open = false;
        prof_tx_open = true;
        prof_tx_us = time_us_32();
        prof_hist_add(PROF_HIST_TURN, prof_tx_us - prof_rx_us);
    }
#endif
}

// ---------------------------------------------------------------------------
// Input devices -> J1 or J2
// ---------------------------------------------------------------------------
enum { KEYBOARD_QUEUE = 16 }; // power of two
static uint8_t keyboard_queue[KEYBOARD_QUEUE][8];
static uint32_t keyboard_head, keyboard_tail;
static mouse_pending_t j1_mouse;
static uint32_t last_target;

static struct {
    bool host_ready;
    uint32_t devices, interfaces;
    uint32_t keyboard_in, mouse_in, other_in; // reports received from the input devices
    uint32_t j1_keyboard_sent, j1_mouse_sent, j1_keyboard_dropped;
    int32_t mouse_dx, mouse_dy;               // sum of the movement received
    int32_t j1_mouse_dx, j1_mouse_dy;         // ... and sent to J1
    uint32_t raw_dump;                        // reports still to print in hex
    uint32_t loop_max_us;
} host;

static void j1_keyboard_put(const uint8_t report[8]) {
    if (keyboard_head - keyboard_tail >= KEYBOARD_QUEUE) {
        ++keyboard_tail; // drop the oldest state
        ++host.j1_keyboard_dropped;
    }
    memcpy(keyboard_queue[keyboard_head++ % KEYBOARD_QUEUE], report, 8);
}

static void route_keyboard(const uint8_t report[8]) {
    if (core0.target == TARGET_J2) {
        input_event_t event = {.kind = EVENT_KEYBOARD};
        memcpy(event.data, report, 8);
        events_put(&event);
    } else {
        j1_keyboard_put(report);
    }
}

static void route_mouse(uint8_t buttons, int dx, int dy, int wheel) {
    host.mouse_dx += dx;
    host.mouse_dy += dy;
#ifdef MOUSE_V2
    telemetry_input(dx, dy);
    mouse_pending_add(&j1_mouse, buttons, dx, dy, wheel);
#else
    if (core0.target == TARGET_J2) {
        const input_event_t event = {.kind = EVENT_MOUSE,
            .data = {buttons, (uint8_t)(int8_t)dx, (uint8_t)(int8_t)dy, (uint8_t)(int8_t)wheel}};
        events_put(&event);
    } else {
        mouse_pending_add(&j1_mouse, buttons, dx, dy, wheel);
    }
#endif
}

// Send what is waiting for J1, as fast as the PC takes it.
static void j1_forward(void) {
    const uint32_t target = core0.target;
    if (target != last_target) {
        // Input moves to the other PC: release everything on the one it leaves.
        if (last_target == TARGET_J1) {
            static const uint8_t released[8];
            j1_keyboard_put(released);
            j1_mouse.buttons = 0;
        }
        last_target = target;
    }
    if (!tud_mounted() || tud_suspended()) {
#ifdef MOUSE_V2
        v2_forward(&j1_mouse, target, J1_HID_MOUSE);
        keyboard_tail = keyboard_head;
        return;
#else
        keyboard_tail = keyboard_head;
        j1_mouse = (mouse_pending_t){0};
        return;
#endif
    }
    if (keyboard_tail != keyboard_head && tud_hid_n_ready(J1_HID_KEYBOARD)) {
        if (tud_hid_n_report(J1_HID_KEYBOARD, 0, keyboard_queue[keyboard_tail % KEYBOARD_QUEUE], 8)) {
            ++keyboard_tail;
            ++host.j1_keyboard_sent;
        }
    }
#ifdef MOUSE_V2
    v2_forward(&j1_mouse, target, J1_HID_MOUSE);
#else
    if (mouse_pending_has(&j1_mouse) && tud_hid_n_ready(J1_HID_MOUSE)) {
        uint8_t report[5];
        mouse_pending_peek(&j1_mouse, report);
        if (tud_hid_n_report(J1_HID_MOUSE, 0, report, sizeof(report))) {
            mouse_pending_commit(&j1_mouse, report);
            host.j1_mouse_dx += (int8_t)report[1];
            host.j1_mouse_dy += (int8_t)report[2];
            ++host.j1_mouse_sent;
        }
    }
#endif
}

// --- TinyUSB device callbacks (J1) ---
uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t type,
                               uint8_t *buffer, uint16_t length) {
    (void)instance; (void)report_id; (void)type; (void)buffer; (void)length;
    return 0;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t type,
                           const uint8_t *buffer, uint16_t length) {
    (void)instance; (void)report_id; (void)type; (void)buffer; (void)length; // keyboard LEDs: ignored
}

void tud_mount_cb(void) { con_printf("J1 mounted\r\n"); }
void tud_umount_cb(void) { con_printf("J1 unmounted\r\n"); }

// --- TinyUSB host callbacks (input ports) ---
void tuh_mount_cb(uint8_t address) {
    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(address, &vid, &pid);
    ++host.devices;
    con_printf("HOST device addr=%u %04X:%04X\r\n", address, vid, pid);
}

void tuh_umount_cb(uint8_t address) {
    if (host.devices) --host.devices;
    con_printf("HOST device addr=%u removed\r\n", address);
}

void tuh_hid_mount_cb(uint8_t address, uint8_t instance, const uint8_t *descriptor, uint16_t length) {
    (void)descriptor;
    const uint8_t protocol = tuh_hid_interface_protocol(address, instance);
    ++host.interfaces;
    con_printf("HOST hid addr=%u inst=%u protocol=%u (%s) report_desc=%u mode=%u\r\n", address, instance, protocol,
               protocol == HID_ITF_PROTOCOL_KEYBOARD ? "keyboard" : protocol == HID_ITF_PROTOCOL_MOUSE ? "mouse" : "other",
               length, tuh_hid_get_protocol(address, instance));
    if (host.raw_dump < RAW_DUMP_AT_MOUNT) host.raw_dump = RAW_DUMP_AT_MOUNT;
    // Only boot keyboards and boot mice are read; other interfaces stay idle.
    if (protocol == HID_ITF_PROTOCOL_KEYBOARD || protocol == HID_ITF_PROTOCOL_MOUSE)
        tuh_hid_receive_report(address, instance);
}

void tuh_hid_umount_cb(uint8_t address, uint8_t instance) {
    if (host.interfaces) --host.interfaces;
    hub_recover_input(instance, true);
    con_printf("HOST hid addr=%u inst=%u removed\r\n", address, instance);
    // Nothing may stay pressed after the device is gone.
    static const uint8_t released[8];
    route_keyboard(released);
    route_mouse(0, 0, 0, 0);
}

void tuh_hid_report_received_cb(uint8_t address, uint8_t instance, const uint8_t *report, uint16_t length) {
    const uint8_t protocol = tuh_hid_interface_protocol(address, instance);
    // TinyUSB reports a failed read as a report of length 0.
    hub_recover_input(instance, length != 0);
    if (host.raw_dump) {
        --host.raw_dump;
        char hex[3 * 16 + 1];
        unsigned used = 0;
        for (unsigned n = 0; n < length && n < 16; ++n) used += (unsigned)snprintf(hex + used, sizeof(hex) - used, " %02X", report[n]);
        hex[used] = 0;
        con_printf("HOST raw addr=%u inst=%u protocol=%u len=%u:%s\r\n", address, instance, protocol, length, hex);
    }
    if (protocol == HID_ITF_PROTOCOL_KEYBOARD && length >= 8) {
        ++host.keyboard_in;
        route_keyboard(report);
    } else if (protocol == HID_ITF_PROTOCOL_MOUSE && length >= 3) {
        // Boot protocol: buttons, X, Y and, on most mice, the wheel.
        ++host.mouse_in;
        route_mouse(report[0], (int8_t)report[1], (int8_t)report[2], length >= 4 ? (int8_t)report[3] : 0);
    } else {
        ++host.other_in;
    }
    tuh_hid_receive_report(address, instance);
}

// ---------------------------------------------------------------------------
// Status
// ---------------------------------------------------------------------------
static uint32_t previous_sof, previous_in;
// Printing the status takes this core more than a millisecond, during which
// no mouse report moves. The mouse build therefore prints it only on request
// ("status"); "status on" brings back the line every second.
#ifdef MOUSE_V2
static bool status_every_second = false;
#else
static bool status_every_second = true;
#endif

static void status_print(void) {
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    const j2_stats_t s = j2_stats; // counters keep moving; this is a snapshot, not an atomic one
    con_printf("ST t=%lu v=" GATE_D_VERSION " mode=%lu target=J%lu key=%lu vbus_hid=%lu vbus_ctrl=%lu 5v=%lu j1=%u/%u "
               "loop0_max=%lu loop1_max=%lu 5v_low=%lu\r\n",
               (unsigned long)now, (unsigned long)core0.mode, (unsigned long)core0.target,
               (unsigned long)core0.key_presses, (unsigned long)core0.vbus_hid_mv, (unsigned long)core0.vbus_ctrl_mv,
               (unsigned long)core0.sys_5v_mv, tud_mounted(), tud_suspended(), (unsigned long)core0.loop_max_us,
               (unsigned long)host.loop_max_us, (unsigned long)core0.sys_5v_low_mv);
    host.loop_max_us = 0;
    con_printf("J2 att=%u cfg=%u addr=%u resets=%lu cfgs=%lu sof/s=%lu in/s=%lu | irq=%lu sof=%lu setup=%lu out=%lu "
               "in=%lu nak=%lu stall=%lu noack=%lu notours=%lu other=%lu garbage=%lu noeop=%lu rxfail=%lu late=%lu txto=%lu "
               "spurious=%lu reqstall=%lu ctrlabort=%lu\r\n",
               j2_attached(), j2_configured(), j2_address(), (unsigned long)s.bus_resets, (unsigned long)s.configured,
               (unsigned long)(s.sof - previous_sof), (unsigned long)(s.in_data - previous_in),
               (unsigned long)s.irq, (unsigned long)s.sof,
               (unsigned long)s.setup, (unsigned long)s.out, (unsigned long)s.in_data, (unsigned long)s.in_nak,
               (unsigned long)s.in_stall, (unsigned long)s.in_noack, (unsigned long)s.not_ours, (unsigned long)s.other,
               (unsigned long)s.garbage, (unsigned long)s.no_eop, (unsigned long)s.rx_fail, (unsigned long)s.late_entry,
               (unsigned long)s.tx_timeout, (unsigned long)s.spurious, (unsigned long)s.stalled_requests,
               (unsigned long)s.ctrl_aborted);
    previous_sof = s.sof;
    previous_in = s.in_data;
    con_printf("J2T level=%lu/%lu/%lu/%lu/%lu kbd=%lu mouse=%lu taken=%lu dropped=%lu dx=%ld dy=%ld\r\n",
               (unsigned long)s.level_hist[0],
               (unsigned long)s.level_hist[1], (unsigned long)s.level_hist[2], (unsigned long)s.level_hist[3],
               (unsigned long)s.level_hist[4], (unsigned long)core0.j2_keyboard_sent,
               (unsigned long)core0.j2_mouse_sent, (unsigned long)core0.j2_events_taken, (unsigned long)events_dropped,
               (long)core0.j2_mouse_dx, (long)core0.j2_mouse_dy);
    pio_usb_diag_frame_t frame = {0};
    pio_usb_diag_ep_t endpoint;
    bool have_frame = false;
    for (unsigned attempt = 0; attempt < 4 && !have_frame; ++attempt) have_frame = pio_usb_diag_get(0, &frame, &endpoint);
    con_printf("HOST ready=%u dev=%lu itf=%lu kbd_in=%lu mouse_in=%lu other_in=%lu dx=%ld dy=%ld | j1 kbd=%lu mouse=%lu "
               "dx=%ld dy=%ld kbd_drop=%lu | frames=%lu gap_max=%lu over1500=%lu busy_max=%lu debounce=%lu retry=%lu/%lu "
               "hub_resets=%lu\r\n",
               host.host_ready, (unsigned long)host.devices, (unsigned long)host.interfaces,
               (unsigned long)host.keyboard_in, (unsigned long)host.mouse_in, (unsigned long)host.other_in,
               (long)host.mouse_dx, (long)host.mouse_dy, (unsigned long)host.j1_keyboard_sent,
               (unsigned long)host.j1_mouse_sent, (long)host.j1_mouse_dx, (long)host.j1_mouse_dy,
               (unsigned long)host.j1_keyboard_dropped, (unsigned long)frame.frames, (unsigned long)frame.gap_max_us,
               (unsigned long)frame.gaps_over_1500, (unsigned long)frame.busy_max_us,
               (unsigned long)hub_debounce_count, (unsigned long)ctrl_retry_count, (unsigned long)ctrl_retry_exhausted,
               (unsigned long)hub_recover_count);
}

static void status_print_trace(void) {
    // Copy first: the handler keeps writing.
    static j2_trace_t copy[J2_TRACE_SIZE];
    const uint32_t count = j2_trace_count;
    for (unsigned n = 0; n < J2_TRACE_SIZE; ++n) copy[n] = j2_trace[n];
    const unsigned available = count < J2_TRACE_SIZE ? count : J2_TRACE_SIZE;
    con_printf("J2X hold=%lu count=%lu what:sync,pid,level,gap_us,polls\r\n", (unsigned long)j2_trace_hold, (unsigned long)count);
    for (unsigned n = 0; n < available; ++n) {
        const j2_trace_t *e = &copy[(count - available + n) % J2_TRACE_SIZE];
        con_printf("%c:%02X,%02X,%u,%u,%u%s", e->what, e->sync, e->pid, e->level, e->gap_us, e->polls,
                   n % 8 == 7 ? "\r\n" : "  ");
    }
    con_printf("\r\n");
}

static void status_print_garbage(void) {
    static j2_garbage_t copy[J2_GARBAGE_SIZE];
    const uint32_t count = j2_garbage_count;
    for (unsigned n = 0; n < J2_GARBAGE_SIZE; ++n) copy[n] = j2_garbage[n];
    const unsigned available = count < J2_GARBAGE_SIZE ? count : J2_GARBAGE_SIZE;
    con_printf("J2G count=%lu before,gap_us:bytes\r\n", (unsigned long)count);
    for (unsigned n = 0; n < available; ++n) {
        const j2_garbage_t *g = &copy[(count - available + n) % J2_GARBAGE_SIZE];
        con_printf("%c,%u:", g->before ? g->before : '-', g->gap_us);
        for (unsigned k = 0; k < g->count && k < J2_GARBAGE_BYTES; ++k) con_printf(" %02X", g->bytes[k]);
        con_printf("\r\n");
    }
}

static void status_print_endpoints(void) {
    for (unsigned index = 0; index < PIO_USB_EP_POOL_CNT; ++index) {
        pio_usb_diag_frame_t frame;
        pio_usb_diag_ep_t e;
        if (!pio_usb_diag_get(index, &frame, &e) || !e.attempts) continue;
        con_printf("PIO_EP slot=%u addr=%u ep=%02X attempts=%lu data=%lu dup=%lu nak=%lu stall=%lu error=%lu unarmed=%lu "
                   "nostart=%lu crc=%lu short=%lu noeop=%lu poll_gap_max=%lu\r\n", index, e.address, e.endpoint,
                   (unsigned long)e.attempts, (unsigned long)e.data, (unsigned long)e.duplicate, (unsigned long)e.nak,
                   (unsigned long)e.stall, (unsigned long)e.error, (unsigned long)e.unarmed, (unsigned long)e.no_start,
                   (unsigned long)e.bad_crc, (unsigned long)e.short_packet, (unsigned long)e.no_eop,
                   (unsigned long)e.poll_gap_max_us);
    }
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
void usb_core_reboot(uint32_t mode) {
    mode_store(mode);
    if (tud_inited()) tud_disconnect();
    watchdog_reboot(0, 0, 50);
    for (;;) tight_loop_contents();
}

void usb_core_bootsel(void) {
    if (tud_inited()) tud_disconnect();
    gpio_put(PIN_HUB_RESET_ASSERT, 1);
    busy_wait_ms(50);
    reset_usb_boot(0, 0);
}

static void command(char *line) {
    char *argument = strchr(line, ' ');
    if (argument) *argument++ = 0;
    const unsigned long number = argument ? strtoul(argument, NULL, 0) : 0;
    if (!strcmp(line, "status")) {
        if (argument && !strcmp(argument, "on")) status_every_second = true;
        else if (argument && !strcmp(argument, "off")) status_every_second = false;
        status_print();
    } else if (!strcmp(line, "pio")) {
        status_print_endpoints();
    } else if (!strcmp(line, "trace")) {
        status_print_trace();
    } else if (!strcmp(line, "garbage")) {
        status_print_garbage();
    } else if (!strcmp(line, "hold")) {
        // Stop the trace around the next unreadable packet ("hold off" lets it run again).
        j2_trace_hold = argument && !strcmp(argument, "off") ? J2_TRACE_RUN : J2_TRACE_ARMED;
        con_printf("HOLD %lu\r\n", (unsigned long)j2_trace_hold);
#ifdef V2_PROFILE
    } else if (!strcmp(line, "prof")) {
        prof_print();
#endif
#ifdef V2_SELFTEST
    } else if (!strcmp(line, "selftest") && argument) {
        const char *second = strchr(argument, ' ');
        selftest_start(number, second ? strtoul(second + 1, NULL, 0) : 1);
#endif
    } else if (!strcmp(line, "ping")) {
        con_printf("PONG %s v=" GATE_D_VERSION "\r\n", argument ? argument : "");
    } else if (!strcmp(line, "bootsel")) {
        con_printf("BOOTSEL\r\n");
        out_flush();
        usb_core_bootsel();
    } else if (!strcmp(line, "mode") && argument && number >= 1 && number <= MODE_ALL) {
        con_printf("MODE %lu, rebooting\r\n", number);
        out_flush();
        usb_core_reboot(number);
    } else if (!strcmp(line, "target") && (number == TARGET_J1 || number == TARGET_J2)) {
        request.target = number;
        con_printf("TARGET request J%lu\r\n", number);
    } else if (!strcmp(line, "j2") && argument) {
        request.attach = !strcmp(argument, "off") ? 1 : 2;
        con_printf("J2 %s\r\n", request.attach == 1 ? "detach" : "attach");
    } else if (!strcmp(line, "reset")) {
        request.stats_reset = 1;
        con_printf("STATS reset\r\n");
    } else if (!strcmp(line, "hubreset")) {
        hub_recover_request(HUB_RECOVER_COMMAND);
    } else if (!strcmp(line, "raw")) {
        host.raw_dump = argument ? number : 16;
    } else if (!strcmp(line, "predelay") && argument) {
        hub_debounce_ms = number > 5000 ? 5000 : number;
        con_printf("PREDELAY %lu\r\n", (unsigned long)hub_debounce_ms);
    } else if (*line) {
        con_printf("commands: status [on|off] pio trace garbage hold [off] ping bootsel mode <1-7> target <1|2> j2 <on|off> reset "
                   "raw [n] predelay <ms> hubreset\r\n");
    }
}

static void console_poll(void) {
    static char line[80];
    static unsigned used;
    // Everything that has arrived is taken in one call: fetching it byte by
    // byte costs about 2000 CPU cycles per byte in the USB library.
    uint8_t data[CFG_TUD_CDC_EP_BUFSIZE];
    while (tud_cdc_available()) {
#ifdef V2_PROFILE
        const uint32_t started = prof_begin();
        unsigned binary = 0;
        if (!prof_rx_open) {
            prof_rx_open = true;
            prof_rx_us = time_us_32();
            prof_phase(PROF_PHASE_RX);
        }
#endif
        const unsigned count = tud_cdc_read(data, sizeof(data));
#ifdef MOUSE_V2
        const uint32_t now = time_us_32();
#endif
        for (unsigned n = 0; n < count;) {
#ifdef MOUSE_V2
            const unsigned frames = control_feed_frames(data + n, count - n, now);
            if (frames) {
                n += frames;
#ifdef V2_PROFILE
                binary += frames;
#endif
                continue;
            }
            if (control_feed_us(data[n], now)) {
                ++n;
                continue;
            }
#endif
            const char c = (char)data[n++];
            if (c == '\r' || c == '\n') {
                line[used] = 0;
                used = 0;
                command(line);
            } else if (used < sizeof(line) - 1) {
                line[used++] = c;
            }
        }
#ifdef V2_PROFILE
        if (binary == count && count == 16) prof_end(PROF_RX_SHORT, started);
        else if (binary == count && count == 32) prof_end(PROF_RX_LONG, started);
#endif
    }
}

// ---------------------------------------------------------------------------
// Core 1 entry
// ---------------------------------------------------------------------------
void usb_core_main(void) {
    const uint32_t mode = core0.mode;
    const bool with_j1 = mode & MODE_J1;
    last_target = core0.target;
#ifdef MOUSE_V2
    control_init();
#endif
    if (with_j1) tud_init(0);
    if (mode & MODE_HOST) {
        pio_usb_configuration_t config = PIO_USB_DEFAULT_CONFIG; // PIO0, DMA channel 0
        config.pin_dp = PIN_PIO_DP;
        config.pinout = PIO_USB_PINOUT_DPDM;
        tuh_configure(1, TUH_CFGID_RPI_PIO_USB_CONFIGURATION, &config);
        host.host_ready = tuh_init(1); // the 1 ms frame timer runs on this core
        // Let the hub out of reset once the host is running.
        busy_wait_ms(20);
        gpio_put(PIN_HUB_RESET_ASSERT, 0);
    }
    con_printf("BOOT gate D v=" GATE_D_VERSION " mode=%lu host=%u built " __DATE__ " " __TIME__ "\r\n",
               (unsigned long)mode, host.host_ready);

    uint32_t next_status = STATUS_PERIOD_MS;
    uint32_t loop_started = time_us_32();
#ifdef V2_PROFILE
    systick_hw->rvr = 0xffffffu;
    systick_hw->cvr = 0;
    systick_hw->csr = 5; // enabled, clocked by the processor
#endif
    for (;;) {
#ifdef V2_PROFILE
        prof_sof_poll();
#endif
        // Order: commands from the PC are read before the mouse report is
        // built, so a command acts on the report of the same pass.
        const uint32_t p0 = prof_begin();
        if (with_j1) {
            tud_task();
            const uint32_t p1 = prof_begin();
            prof_end(PROF_TUD, p0);
            console_poll();
            prof_end(PROF_CONSOLE, p1);
        }
        const uint32_t p2 = prof_begin();
        if (host.host_ready) tuh_task();
        const uint32_t p3 = prof_begin();
        prof_end(PROF_TUH, p2);
        if (with_j1) {
#ifdef MOUSE_V2
            control_tick_us(time_us_32());
#endif
            const uint32_t p4 = prof_begin();
            prof_end(PROF_TICK, p3);
            j1_forward();
            const uint32_t p5 = prof_begin();
            prof_end(PROF_FORWARD, p4);
            out_flush();
            prof_end(PROF_FLUSH, p5);
#ifdef V2_SELFTEST
            selftest_poll(8);
#endif
        }
        prof_end(PROF_LOOP, p0);
        const uint32_t now_us = time_us_32();
        const uint32_t elapsed = now_us - loop_started;
        loop_started = now_us;
        if (elapsed > host.loop_max_us) host.loop_max_us = elapsed;
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        if (hub_recover_busy) hub_recover_task(now);
        if ((int32_t)(now - next_status) >= 0) {
            next_status = now + STATUS_PERIOD_MS;
            if (with_j1 && status_every_second) status_print();
        }
    }
}
