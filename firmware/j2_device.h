// USB full-speed device on the J2 ("CTRL") port, bit-banged with PIO1.
//
// Everything here runs on the core that called j2_init(): the packet handler
// as the PIO1 interrupt at the highest priority, the rest from j2_task().
// The USB host role (PIO0, TinyUSB) and the J1 port never touch this state.
#ifndef J2_DEVICE_H
#define J2_DEVICE_H
#include <stdbool.h>
#include <stdint.h>

enum { J2_EP_CONTROL = 0, J2_EP_KEYBOARD = 1, J2_EP_MOUSE = 2, J2_EP_VENDOR = 3, J2_EP_COUNT = 4 };
enum { J2_LEVEL_BUCKETS = 5 };

// Counters. Written by the J2 core only; other code may read them at any time.
typedef struct {
    // Packets seen by the interrupt handler.
    uint32_t irq;         // handler passes
    uint32_t spurious;    // entries without a packet start flag
    uint32_t sof;         // start-of-frame tokens (1000 per second on an active bus)
    uint32_t setup;       // SETUP transactions accepted
    uint32_t out;         // OUT data packets accepted on endpoint 0
    uint32_t in_data;     // IN: data sent and acknowledged by the host
    uint32_t in_nak;      // IN: answered NAK (nothing to send)
    uint32_t in_stall;    // IN: answered STALL
    uint32_t in_noack;    // IN: data sent but no ACK came back (it is sent again)
    uint32_t not_ours;    // token for another address or endpoint
    uint32_t other;       // well-formed packet that is not a token (a handshake or data for another device)
    uint32_t garbage;     // no SYNC byte, or a packet that ended early
    uint32_t no_eop;      // ... of which: no end of packet came at all
    uint32_t rx_fail;     // SETUP/OUT data with a bad CRC or length (not acknowledged)
    uint32_t late_entry;  // the packet had already ended when the handler started: no answer sent
    uint32_t tx_timeout;  // the transmitter did not finish in time
    // Handler entry timing: bytes of the packet that had already arrived when
    // the handler (or its next pass) started: 0, 1, 2, 3, 4 or more. A token is
    // four bytes long; an entry after its end is counted in late_entry.
    uint32_t level_hist[J2_LEVEL_BUCKETS];
    uint32_t ctrl_aborted; // a SETUP arrived while a packet of the previous request was still waiting to be collected
    // Task level.
    uint32_t bus_resets, configured, stalled_requests;
} j2_stats_t;
extern volatile j2_stats_t j2_stats;

// The most recent handler passes, oldest overwritten: j2_trace[n % J2_TRACE_SIZE]
// for n < j2_trace_count.
enum { J2_TRACE_SIZE = 64 }; // power of two
enum {
    J2_TRACE_SOF = 'S', J2_TRACE_SETUP = 'U', J2_TRACE_OUT = 'O', J2_TRACE_IN_DATA = 'D', J2_TRACE_IN_NAK = 'n',
    J2_TRACE_IN_NOACK = '!', J2_TRACE_NOT_OURS = 'x', J2_TRACE_OTHER = 'o', J2_TRACE_GARBAGE = 'g',
    J2_TRACE_RX_FAIL = 'f', J2_TRACE_LATE = 'L',
};
typedef struct {
    char what;         // J2_TRACE_*
    uint8_t sync, pid; // first two bytes as received (0 if they did not arrive)
    uint8_t level;     // bytes already received when the handler started
    uint16_t gap_us;   // time since the end of the previous pass
    uint8_t polls;     // polls spent waiting for the first byte
    uint8_t reserved;
} j2_trace_t;
extern volatile j2_trace_t j2_trace[J2_TRACE_SIZE];
extern volatile uint32_t j2_trace_count;
// Write J2_TRACE_ARMED to stop the trace half a buffer after the next
// unreadable packet; it then reads J2_TRACE_HELD until J2_TRACE_RUN is written.
// J2_TRACE_ON_ABORT (the state after start-up) stops it at once when a control
// request is cut short by the next SETUP.
enum { J2_TRACE_RUN = 0, J2_TRACE_ARMED = 1, J2_TRACE_CLOSING = 2, J2_TRACE_HELD = 3, J2_TRACE_ON_ABORT = 4 };
extern volatile uint32_t j2_trace_hold;

// The most recent unreadable packets: the bytes that were received.
enum { J2_GARBAGE_SIZE = 16, J2_GARBAGE_BYTES = 10 };
typedef struct {
    uint8_t count;                   // bytes[] in use
    char before;                     // what the pass before it was
    uint16_t gap_us;                 // time since the end of that pass
    uint8_t bytes[J2_GARBAGE_BYTES]; // SYNC, PID and what followed
} j2_garbage_t;
extern volatile j2_garbage_t j2_garbage[J2_GARBAGE_SIZE];
extern volatile uint32_t j2_garbage_count;

void j2_init(void);
// Connect to or disconnect from the host by switching the D+ pull-up.
void j2_attach(bool on);
bool j2_attached(void);
// Call as often as possible from the main loop.
void j2_task(void);
bool j2_configured(void);
uint8_t j2_address(void);
// Queue one report on an interrupt endpoint (1..3). False while the previous
// report has not been collected by the host, or while not configured.
bool j2_report(unsigned ep, const uint8_t *data, unsigned len);
bool j2_report_busy(unsigned ep);
// Reports the host has acknowledged on an endpoint since start-up.
uint32_t j2_reports_sent(unsigned ep);
void j2_stats_reset(void);

// Provided by the application.
void j2_vendor_command_cb(const uint8_t *data, unsigned len); // SET_REPORT on the vendor interface
void j2_keyboard_leds_cb(uint8_t leds);                       // SET_REPORT on the keyboard interface
// result: number of IN bytes offered, or one of the J2_SETUP_* values
enum { J2_SETUP_STALL = -1, J2_SETUP_STATUS = -2, J2_SETUP_OUT_DATA = -3 };
void j2_setup_trace_cb(const uint8_t setup[8], int result);
#endif
