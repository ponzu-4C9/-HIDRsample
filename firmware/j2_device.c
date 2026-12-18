// USB full-speed device on J2, using the PIO programs of Pico-PIO-USB on PIO1.
//
// Only the bus set-up (pio_usb_bus_init) and the packet encoder of the library
// are used. They work on the port structure given to them, so the host role
// on PIO0 shares no state with this file. The device packet handler and the
// control endpoint are written here because the library's own device code
//   - re-arms the receiver several bit times after a token or handshake, too
//     late for a host that sends the next packet after two bit times;
//   - does not reset the decoder's count of 1 bits when it re-arms, so the
//     first bit after a packet that ended in 1 bits is dropped as a stuffed bit;
//   - ignores whether the host acknowledged an IN packet;
//   - shares the endpoint table with the host role.
//
// The interrupt handler has two layers: j2_front.S does everything that must
// happen within a few bit times (cycle counts are in that file), and j2_isr()
// below does the bookkeeping afterwards.
#include <stddef.h>
#include <string.h>
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/pio.h"
#include "hardware/structs/nvic.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "pico/stdlib.h"
#include "pio_usb.h"
#include "pio_usb_ll.h"
#include "usb_crc.h"
#include "tusb.h"
#include "pins.h"
#include "j2_descriptors.h"
#include "j2_device.h"
#include "j2_front.h"

#define J2_PIO pio1
enum { J2_PIO_NUM = 1, J2_SM_TX = 0, J2_SM_RX = 1, J2_SM_EOP = 2, J2_DMA_CH = 1, J2_IRQ = PIO1_IRQ_0 };

// PIO interrupt flags (all three state machines are in the same PIO block).
#define FLAG_TX_EOP (1u << IRQ_TX_EOP)       // our end of packet has started
#define FLAG_RX_EOP (1u << IRQ_RX_EOP)       // end of a received packet; the edge detector waits until it is cleared
#define FLAG_RX_START (1u << IRQ_RX_START)   // start of a received packet; raises the interrupt
#define FLAG_RX_ALL (FLAG_RX_EOP | FLAG_RX_START | (1u << IRQ_RX_BS_ERR) | (1u << DECODER_TRIGGER))
#define RX_RESTART (1u << (PIO_CTRL_SM_RESTART_LSB + J2_SM_RX))
#define RX_EMPTY (1u << (PIO_FSTAT_RXEMPTY_LSB + J2_SM_RX))
#define LINE_MASK ((1u << PIN_J2_DP) | (1u << PIN_J2_DM))

// "jmp 4, side J": the transmitter starts driving the bus.
#define TX_START_INSTR 0x1004u
// "set x, 0": the decoder's idea of the previous line state.
#define RX_SET_X_INSTR 0xe020u

// Loop counts for bounded waits, seven CPU cycles per pass.
enum {
    POLLS_FIRST = 40,     // first byte of a packet that raised the interrupt (it is 8 bit times long)
    POLLS_HANDSHAKE = 60, // first byte of the host's ACK after our data (up to 18 + 8 bit times)
    SPIN_TX_SHORT = 96,   // our handshake (18 bit times)
    SPIN_TX_DATA = 4000,  // our longest data packet
    SPIN_PACKET = 1200,   // rest of a packet that is being skipped (the longest takes 60 us)
};
enum { ENC_MAX = (64 + 4) * 2 * 7 / 6 + 2 };

// "jmp <first instruction of the decoder>", which is "set y, 6". y counts the
// 1 bits in a row; a packet that ends in 1 bits can leave it at 0, and the
// first bit of the next packet would then be dropped as a stuffed bit.
#define RX_JMP_START_INSTR ((uint32_t)J2_RX_PROGRAM_OFFSET)

// Re-arm the receiver for the next packet: decoder back to its start with the
// previous line state J and no bits counted, then let the edge detector look
// for the next packet. The edge detector waits at "irq wait EOP" until the
// flag is cleared and then looks for the next K state, so this may be done
// while the bus is still in SE0 or J.
#define RX_REARM() do { \
        pio->sm[J2_SM_RX].instr = RX_JMP_START_INSTR; \
        pio->sm[J2_SM_RX].instr = RX_SET_X_INSTR; \
        hw_set_bits(&pio->ctrl, RX_RESTART); \
        pio->irq = FLAG_RX_ALL; \
    } while (0)
// The same after a packet that was not read out. The eight-entry RX FIFO may
// have filled up, which leaves the decoder stuck in the middle of a bit:
// empty the FIFO first so that it can finish.
#define RX_RESET() do { \
        RX_FIFO_CLEAR(); \
        RX_REARM(); \
        RX_FIFO_CLEAR(); \
    } while (0)
#define RX_FIFO_CLEAR() do { \
        hw_xor_bits(&pio->sm[J2_SM_RX].shiftctrl, PIO_SM0_SHIFTCTRL_FJOIN_RX_BITS); \
        hw_xor_bits(&pio->sm[J2_SM_RX].shiftctrl, PIO_SM0_SHIFTCTRL_FJOIN_RX_BITS); \
    } while (0)

// Wait until a PIO interrupt flag rises and re-arm the receiver immediately:
// 11 cycles from the read that sees the flag to the last of the three writes.
// `shift` is the flag's bit number plus one. False on timeout, in which case
// nothing was written.
#define J2_STRING_(x) #x
#define J2_STRING(x) J2_STRING_(x)
#define SHIFT_TX_EOP 1 // IRQ_TX_EOP + 1: the flag is shifted into the carry
#define SHIFT_RX_EOP 3 // IRQ_RX_EOP + 1
#define WAIT_THEN_REARM(result, spins, shift) do { \
        uint32_t wait_n = (spins) + 1, wait_t; \
        io_rw_32 *const wait_instr = &pio->sm[J2_SM_RX].instr; \
        *wait_instr = RX_JMP_START_INSTR; \
        io_rw_32 *const wait_ctrl = hw_set_alias(&pio->ctrl); \
        const uint32_t wait_setx = RX_SET_X_INSTR, wait_restart = RX_RESTART; \
        pico_default_asm_volatile( \
            "1: subs %[n], #1\n" \
            "   beq 2f\n" \
            "   ldr %[t], [%[pio], #48]\n" \
            "   lsrs %[t], %[t], #" J2_STRING(shift) "\n" \
            "   bcc 1b\n" \
            "   str %[setx], [%[instr]]\n" \
            "   str %[restart], [%[ctrl]]\n" \
            "   movs %[t], #30\n" \
            "   str %[t], [%[pio], #48]\n" \
            "2:\n" \
            : [n] "+l" (wait_n), [t] "=&l" (wait_t) \
            : [pio] "l" (pio), [setx] "l" (wait_setx), [instr] "l" (wait_instr), \
              [restart] "l" (wait_restart), [ctrl] "l" (wait_ctrl) \
            : "cc", "memory"); \
        (result) = wait_n != 0; \
    } while (0)
static_assert(offsetof(pio_hw_t, irq) == 48 && FLAG_RX_ALL == 30 && IRQ_TX_EOP == 0 && IRQ_RX_EOP == 2,
              "WAIT_THEN_REARM and j2_front.S have these values written into them");

// An IN endpoint. The task encodes a packet and sets `armed`; the interrupt
// handler sends it when the host asks and clears `armed` once the host has
// acknowledged it. The task never touches `enc` while `armed` is set.
// j2_front.S reads the first five fields.
typedef struct {
    uint32_t tok;               // token payload (address, endpoint, CRC5) that addresses this endpoint
    volatile uint32_t armed;
    uint8_t *enc;               // PIO-encoded packet
    uint32_t enc_len;
    const uint32_t *handshake;  // answer while not armed: NAK or STALL
    volatile uint8_t stalled;
    volatile uint8_t toggle;    // DATA0/DATA1 of the next packet to encode
    volatile uint8_t done;
    uint8_t reserved;
    volatile uint32_t sent;     // packets the host has acknowledged
    uint32_t unused;
} in_ep_t;
static_assert(offsetof(in_ep_t, tok) == J2_EP_TOK && offsetof(in_ep_t, armed) == J2_EP_ARMED &&
              offsetof(in_ep_t, enc) == J2_EP_ENC && offsetof(in_ep_t, enc_len) == J2_EP_ENC_LEN &&
              offsetof(in_ep_t, handshake) == J2_EP_HANDSHAKE && sizeof(in_ep_t) == 1 << J2_EP_SHIFT &&
              J2_EP_COUNT == J2_EP_COUNT_ASM, "j2_front.S uses this layout");
in_ep_t j2_in_ep[J2_EP_COUNT];
#define in_ep j2_in_ep

static uint8_t enc_buffer[J2_EP_COUNT][ENC_MAX];

static struct {
    pio_port_t pp;
    root_port_t root;
    uint32_t ack_w[5], nak_w[5], stall_w[5]; // encoded handshakes, shifted for the TX FIFO
    uint32_t tok_next[J2_EP_COUNT];  // token payloads for the address given by SET_ADDRESS
    uint32_t eop_start_instr;        // sends the edge detector back to "wait for a packet"
    volatile uint8_t addr, addr_next, addr_pending;
    volatile uint8_t ep0_out_stalled;
    volatile uint8_t ep0_out_expect; // OUT data bytes the current request announced
    volatile uint8_t ep0_out_ready;  // ... and they have arrived in ep0_out
    volatile uint8_t ep0_out_len;
    volatile uint32_t setup_seq;     // incremented for every SETUP
    uint8_t setup[8];
    uint8_t ep0_out[64];
    uint8_t rx[J2_RX_MAX];
    uint32_t last_packet_us;
    uint32_t trace_left;
    char last_what;
    bool attached, init_ok;
} j2;

volatile j2_stats_t j2_stats;
volatile j2_trace_t j2_trace[J2_TRACE_SIZE];
volatile uint32_t j2_trace_count;
volatile uint32_t j2_trace_hold;
volatile j2_garbage_t j2_garbage[J2_GARBAGE_SIZE];
volatile uint32_t j2_garbage_count;

// ---------------------------------------------------------------------------
// Interrupt handler: one USB packet, or a whole transaction
// ---------------------------------------------------------------------------
#pragma GCC push_options
// No library calls from the handler: keep the small copy loops as loops.
#pragma GCC optimize("O3", "no-tree-loop-distribute-patterns")

static inline __force_inline void trace_add(char what, uint32_t front, uint32_t level) {
    if (j2_trace_hold == J2_TRACE_HELD) return;
    const uint32_t now_us = timer_hw->timerawl;
    const uint32_t gap = now_us - j2.last_packet_us;
    j2.last_packet_us = now_us;
    volatile j2_trace_t *const entry = &j2_trace[j2_trace_count % J2_TRACE_SIZE];
    entry->what = what;
    entry->sync = (uint8_t)(front >> 8);
    entry->pid = (uint8_t)(front >> 16);
    entry->level = (uint8_t)level;
    entry->gap_us = gap > 0xffff ? 0xffff : (uint16_t)gap;
    entry->polls = (uint8_t)(front >> 24);
    ++j2_trace_count;
    // "hold": keep the packets around the next unreadable one.
    if (j2_trace_hold == J2_TRACE_ARMED && (what == J2_TRACE_GARBAGE || what == J2_TRACE_LATE)) {
        j2_trace_hold = J2_TRACE_CLOSING;
        j2.trace_left = J2_TRACE_SIZE / 2;
    } else if (j2_trace_hold == J2_TRACE_CLOSING && !--j2.trace_left) {
        j2_trace_hold = J2_TRACE_HELD;
    }
}

static void __no_inline_not_in_flash_func(j2_isr)(void) {
    PIO const pio = J2_PIO;
    if (!(pio->irq & FLAG_RX_START)) {
        ++j2_stats.spurious;
        return;
    }
    for (;;) {
        const uint32_t flags = pio->irq;
        const uint32_t level = (pio->flevel >> PIO_FLEVEL_RX1_LSB) & 0xfu;
        in_ep_t *awaiting = NULL; // endpoint whose data packet is waiting for the host's ACK
        uint64_t front = 0;
        uint32_t kind, sync, pid, tok;
        char what;
        bool hit;
        uint8_t extra[J2_GARBAGE_BYTES];
        unsigned extra_count = 0;

        if (flags & FLAG_RX_EOP) {
            // The packet is already over. The time to answer it may have
            // passed, and a DATA packet behind it was not received.
            ++j2_stats.late_entry;
            RX_RESET();
            what = J2_TRACE_LATE;
            goto done;
        }
        front = j2_front(POLLS_FIRST);
    packet:
        kind = (uint32_t)front & 0xff;
        sync = ((uint32_t)front >> 8) & 0xff;
        pid = ((uint32_t)front >> 16) & 0xff;
        tok = (uint32_t)(front >> 32);

        if (awaiting) {
            // The packet after our data: the host's ACK, or something else.
            in_ep_t *const ep = awaiting;
            awaiting = NULL;
            if (kind == J2_KIND_HANDSHAKE && sync == USB_SYNC && pid == USB_PID_ACK) {
                ep->armed = 0;
                ep->toggle ^= 1;
                ep->done = 1;
                ++ep->sent;
                if (ep == &in_ep[0] && j2.addr_pending) {
                    // Status stage of SET_ADDRESS: answer to the new address from now on.
                    for (unsigned n = 0; n < J2_EP_COUNT; ++n) in_ep[n].tok = j2.tok_next[n];
                    j2.addr = j2.addr_next;
                    j2.addr_pending = 0;
                }
                ++j2_stats.in_data;
                what = J2_TRACE_IN_DATA;
                goto done;
            }
            // No ACK: the packet stays armed and is sent again with the same
            // toggle. Whatever arrived instead is handled as its own packet.
            ++j2_stats.in_noack;
            if (kind == J2_KIND_NOTHING) {
                RX_RESET();
                what = J2_TRACE_IN_NOACK;
                goto done;
            }
            trace_add(J2_TRACE_IN_NOACK, 0, level);
        }

        switch (kind) {
        case J2_KIND_HANDSHAKE: // receiver already re-armed
            if (sync == USB_SYNC) { ++j2_stats.other; what = J2_TRACE_OTHER; }
            else { ++j2_stats.garbage; what = J2_TRACE_GARBAGE; }
            break;

        case J2_KIND_IN_OTHER:  // receiver already re-armed
            ++j2_stats.not_ours;
            what = J2_TRACE_NOT_OURS;
            break;

        case J2_KIND_IN_HANDSHAKE: {
            // NAK or STALL is on its way; listen again when it ends.
            WAIT_THEN_REARM(hit, SPIN_TX_SHORT, SHIFT_TX_EOP);
            if (!hit) { ++j2_stats.tx_timeout; RX_REARM(); }
            if (in_ep[(tok >> 7) & (J2_EP_COUNT - 1)].stalled) ++j2_stats.in_stall; else ++j2_stats.in_nak;
            what = J2_TRACE_IN_NAK;
            break;
        }

        case J2_KIND_IN_DATA:
            // Our data packet is on its way. When it ends, listen for the ACK.
            WAIT_THEN_REARM(hit, SPIN_TX_DATA, SHIFT_TX_EOP);
            if (!hit) { ++j2_stats.tx_timeout; RX_REARM(); }
            awaiting = &in_ep[(tok >> 7) & (J2_EP_COUNT - 1)];
            front = j2_front(POLLS_HANDSHAKE);
            goto packet;

        case J2_KIND_TOKEN: {   // SOF, SETUP or OUT; receiver already re-armed
            if (pid == USB_PID_SOF) {
                ++j2_stats.sof;
                what = J2_TRACE_SOF;
                break;
            }
            if (tok != in_ep[0].tok) {
                // Not for this device. The DATA packet that follows is skipped as "other".
                ++j2_stats.not_ours;
                what = J2_TRACE_NOT_OURS;
                break;
            }
            // DATA packet for endpoint 0: acknowledged if it is intact.
            const bool stall = pid == USB_PID_OUT && j2.ep0_out_stalled;
            const uint32_t result = j2_data_ack(j2.rx, stall ? j2.stall_w : j2.ack_w, stall);
            const uint32_t count = result & 0xffff;
            if (result & J2_DATA_SENT) {
                WAIT_THEN_REARM(hit, SPIN_TX_SHORT, SHIFT_TX_EOP);
                if (!hit) { ++j2_stats.tx_timeout; RX_REARM(); }
            } else {
                RX_RESET();
            }
            const uint8_t *const buf = j2.rx;
            if (!(result & J2_DATA_GOOD)) {
                ++j2_stats.rx_fail;
                what = J2_TRACE_RX_FAIL;
            } else if (stall) {
                what = J2_TRACE_OUT; // answered STALL; nothing to deliver
            } else if (pid == USB_PID_SETUP) {
                if (count == 8 + 4) {
                    // A new request ends whatever the previous one left behind.
                    if (in_ep[0].armed) {
                        ++j2_stats.ctrl_aborted;
                        if (j2_trace_hold == J2_TRACE_ARMED || j2_trace_hold == J2_TRACE_ON_ABORT) j2_trace_hold = J2_TRACE_HELD;
                    }
                    in_ep[0].armed = 0;
                    in_ep[0].stalled = 0;
                    in_ep[0].handshake = j2.nak_w;
                    in_ep[0].done = 0;
                    j2.ep0_out_stalled = 0;
                    j2.ep0_out_ready = 0;
                    j2.addr_pending = 0;
                    for (unsigned n = 0; n < 8; ++n) j2.setup[n] = buf[2 + n];
                    const uint32_t length = buf[8] | (uint32_t)buf[9] << 8;
                    j2.ep0_out_expect = (!(buf[2] & 0x80) && length && length <= 64) ? (uint8_t)length : 0;
                    ++j2.setup_seq;
                    ++j2_stats.setup;
                    what = J2_TRACE_SETUP;
                } else {
                    ++j2_stats.rx_fail;
                    what = J2_TRACE_RX_FAIL;
                }
            } else {
                // OUT: data of a host-to-device request, or the empty status
                // packet that ends a device-to-host request.
                const uint32_t length = count - 4;
                if (length && j2.ep0_out_expect) {
                    const uint32_t take = length < sizeof(j2.ep0_out) ? length : sizeof(j2.ep0_out);
                    for (unsigned n = 0; n < take; ++n) j2.ep0_out[n] = buf[2 + n];
                    j2.ep0_out_len = (uint8_t)take;
                    j2.ep0_out_expect = 0;
                    j2.ep0_out_ready = 1;
                }
                ++j2_stats.out;
                what = J2_TRACE_OUT;
            }
            break;
        }

        default: // J2_KIND_OTHER, J2_KIND_GARBAGE, J2_KIND_NOTHING: nothing re-armed yet
            if (kind == J2_KIND_OTHER && sync == USB_SYNC) { ++j2_stats.other; what = J2_TRACE_OTHER; }
            else { ++j2_stats.garbage; what = J2_TRACE_GARBAGE; }
            // Let the packet end, reading it out so that the decoder keeps
            // running, but do not wait longer than a packet can be.
            {
                uint32_t spin = SPIN_PACKET;
                while (!(pio->irq & FLAG_RX_EOP)) {
                    if (!(pio->fstat & RX_EMPTY)) {
                        const uint32_t byte = pio->rxf[J2_SM_RX] >> 24;
                        if (extra_count < sizeof(extra)) extra[extra_count++] = (uint8_t)byte;
                    }
                    if (!--spin) {
                        // No end of packet: it was not a packet (a glitch, or a
                        // cable being pulled). The edge detector is still counting
                        // bits; send it back to waiting for a packet.
                        ++j2_stats.no_eop;
                        pio->sm[J2_SM_EOP].instr = j2.eop_start_instr;
                        break;
                    }
                }
                while (extra_count < sizeof(extra) && !(pio->fstat & RX_EMPTY))
                    extra[extra_count++] = (uint8_t)(pio->rxf[J2_SM_RX] >> 24);
                RX_RESET();
            }
            if (what == J2_TRACE_GARBAGE) {
                // Keep what was received, for the "garbage" command.
                volatile j2_garbage_t *const g = &j2_garbage[j2_garbage_count % J2_GARBAGE_SIZE];
                unsigned n = 0;
                if (kind != J2_KIND_NOTHING) { g->bytes[n++] = (uint8_t)sync; g->bytes[n++] = (uint8_t)pid; }
                if (pid == USB_PID_IN || (kind == J2_KIND_GARBAGE && tok)) {
                    g->bytes[n++] = (uint8_t)tok; g->bytes[n++] = (uint8_t)(tok >> 8);
                }
                for (unsigned k = 0; k < extra_count && n < J2_GARBAGE_BYTES; ++k) g->bytes[n++] = extra[k];
                g->count = (uint8_t)n;
                g->before = j2.last_what;
                const uint32_t gap = timer_hw->timerawl - j2.last_packet_us;
                g->gap_us = gap > 0xffff ? 0xffff : (uint16_t)gap;
                ++j2_garbage_count;
            }
            break;
        }

    done:
        nvic_hw->icpr = 1u << J2_IRQ;
        // Statistics, after everything time critical.
        ++j2_stats.irq;
        {
            ++j2_stats.level_hist[level < J2_LEVEL_BUCKETS ? level : J2_LEVEL_BUCKETS - 1];
            trace_add(what, (uint32_t)front, level);
            j2.last_what = what;
        }
        // Take the next packet at once if it has already started.
        if (!(pio->irq & FLAG_RX_START)) return;
    }
}
#pragma GCC pop_options

// ---------------------------------------------------------------------------
// Task level
// ---------------------------------------------------------------------------

static struct {
    uint32_t seq;          // the SETUP being served
    const uint8_t *in_ptr; // device-to-host data still to send
    uint32_t in_left;
    bool in_active, in_zlp;
    bool out_pending;      // host-to-device data awaited before the status stage
    uint8_t config;
    uint8_t protocol[J2_ITF_COUNT];
    uint8_t idle[J2_ITF_COUNT];
    uint8_t scratch[J2_VENDOR_REPORT_SIZE];
} ctrl;

static bool se0_seen, in_reset;
static uint32_t se0_since;

static void token_table(uint32_t *table, uint8_t address) {
    for (unsigned ep = 0; ep < J2_EP_COUNT; ++ep) {
        const uint16_t field = (uint16_t)(address | ep << 7);
        table[ep] = field | (uint32_t)calc_usb_crc5(field) << 11;
    }
}

static uint32_t encode_packet(uint8_t *enc, bool data1, const uint8_t *data, uint32_t len) {
    uint8_t raw[64 + 4];
    raw[0] = USB_SYNC;
    raw[1] = data1 ? USB_PID_DATA1 : USB_PID_DATA0;
    if (len) memcpy(raw + 2, data, len);
    const uint16_t crc = len ? calc_usb_crc16(data, (uint16_t)len) : 0; // the CRC16 of no data is 0
    raw[2 + len] = (uint8_t)crc;
    raw[3 + len] = (uint8_t)(crc >> 8);
    return pio_usb_ll_encode_tx_data(raw, (uint8_t)(len + 4), enc);
}

static void encode_handshake(uint32_t *words, uint8_t pid) {
    const uint8_t raw[2] = {USB_SYNC, pid};
    uint8_t enc[8];
    pio_usb_ll_encode_tx_data(raw, 2, enc);
    for (unsigned n = 0; n < 5; ++n) words[n] = (uint32_t)enc[n] << 24;
}

// Callers hold off the interrupt handler.
static void ep_set_stalled(unsigned n, bool stalled) {
    in_ep[n].stalled = stalled;
    in_ep[n].handshake = stalled ? j2.stall_w : j2.nak_w;
}

// Arm endpoint 0 IN, unless a newer SETUP has arrived in the meantime.
static bool ep0_arm(const uint8_t *data, uint32_t len) {
    in_ep_t *const ep = &in_ep[0];
    const uint32_t enc_len = encode_packet(ep->enc, ep->toggle, data, len);
    const uint32_t irq = save_and_disable_interrupts();
    const bool current = j2.setup_seq == ctrl.seq;
    if (current) {
        ep->enc_len = enc_len;
        ep->done = 0;
        ep->armed = 1;
    }
    restore_interrupts(irq);
    return current;
}

static void control_in_continue(void) {
    if (!ctrl.in_active || in_ep[0].armed) return;
    if (ctrl.in_left) {
        const uint32_t chunk = ctrl.in_left > 64 ? 64 : ctrl.in_left;
        if (!ep0_arm(ctrl.in_ptr, chunk)) { ctrl.in_active = false; return; }
        ctrl.in_ptr += chunk;
        ctrl.in_left -= chunk;
        if (!ctrl.in_left && (chunk < 64 || !ctrl.in_zlp)) ctrl.in_active = false;
    } else {
        // Empty packet: the data ended on a packet boundary before the requested length.
        ep0_arm(NULL, 0);
        ctrl.in_active = false;
    }
}

// Data stage of a device-to-host request. Returns the number of bytes offered.
static int control_in(const uint8_t *data, uint32_t len, uint32_t requested) {
    if (len > requested) len = requested;
    ctrl.in_ptr = data;
    ctrl.in_left = len;
    ctrl.in_zlp = len < requested && len % 64 == 0;
    ctrl.in_active = true;
    in_ep[0].toggle = 1;
    control_in_continue();
    return (int)len;
}

// Status stage of a host-to-device request: an empty DATA1 packet.
static int control_status(void) {
    ctrl.in_active = false;
    in_ep[0].toggle = 1;
    ep0_arm(NULL, 0);
    return J2_SETUP_STATUS;
}

static int control_stall(void) {
    const uint32_t irq = save_and_disable_interrupts();
    if (j2.setup_seq == ctrl.seq) {
        ep_set_stalled(0, true);
        j2.ep0_out_stalled = 1;
    }
    restore_interrupts(irq);
    ++j2_stats.stalled_requests;
    return J2_SETUP_STALL;
}

static void endpoints_reset(void) {
    for (unsigned n = 1; n < J2_EP_COUNT; ++n) {
        in_ep[n].armed = 0;
        ep_set_stalled(n, false);
        in_ep[n].toggle = 0;
        in_ep[n].done = 0;
    }
}

static void set_configuration(uint8_t value) {
    const uint32_t irq = save_and_disable_interrupts();
    endpoints_reset();
    ctrl.config = value;
    restore_interrupts(irq);
    if (value) ++j2_stats.configured;
}

// Back to the state after a bus reset: address 0, not configured.
static void device_reset(void) {
    PIO const pio = J2_PIO;
    uint32_t table[J2_EP_COUNT];
    token_table(table, 0);
    const uint32_t irq = save_and_disable_interrupts();
    for (unsigned n = 0; n < J2_EP_COUNT; ++n) in_ep[n].tok = table[n];
    j2.addr = 0;
    j2.addr_pending = 0;
    j2.ep0_out_stalled = 0;
    j2.ep0_out_expect = 0;
    j2.ep0_out_ready = 0;
    in_ep[0].armed = 0;
    ep_set_stalled(0, false);
    in_ep[0].done = 0;
    endpoints_reset();
    ctrl.config = 0;
    ctrl.in_active = false;
    ctrl.out_pending = false;
    ctrl.seq = j2.setup_seq;
    memset(ctrl.protocol, 1, sizeof(ctrl.protocol)); // report protocol
    memset(ctrl.idle, 0, sizeof(ctrl.idle));
    pio->sm[J2_SM_EOP].instr = j2.eop_start_instr;
    RX_RESET();
    nvic_hw->icpr = 1u << J2_IRQ;
    restore_interrupts(irq);
}

static void handle_setup(void) {
    uint8_t s[8];
    uint32_t seq;
    do {
        seq = j2.setup_seq;
        memcpy(s, j2.setup, sizeof(s));
    } while (seq != j2.setup_seq);
    ctrl.seq = seq;
    ctrl.in_active = false;
    ctrl.out_pending = false;

    const uint8_t type = s[0], request = s[1];
    const uint16_t value = (uint16_t)(s[2] | s[3] << 8);
    const uint16_t index = (uint16_t)(s[4] | s[5] << 8);
    const uint16_t length = (uint16_t)(s[6] | s[7] << 8);
    const uint8_t *data = NULL;
    uint16_t len = 0;
    int result = J2_SETUP_STALL;
    bool handled = false;

    switch (type) {
    case 0x80: // standard, device, device-to-host
        if (request == TUSB_REQ_GET_DESCRIPTOR) {
            const uint8_t kind = (uint8_t)(value >> 8), number = (uint8_t)value;
            if (kind == TUSB_DESC_DEVICE) { data = j2_desc_device; len = sizeof(j2_desc_device); }
            else if (kind == TUSB_DESC_CONFIGURATION && number == 0) { data = j2_desc_config; len = j2_desc_config_len; }
            else if (kind == TUSB_DESC_STRING) data = j2_desc_string(number, &len);
            // Device qualifier, BOS, the Microsoft OS string and so on: STALL.
        } else if (request == TUSB_REQ_GET_STATUS) {
            ctrl.scratch[0] = ctrl.scratch[1] = 0;
            data = ctrl.scratch; len = 2;
        } else if (request == TUSB_REQ_GET_CONFIGURATION) {
            ctrl.scratch[0] = ctrl.config;
            data = ctrl.scratch; len = 1;
        }
        break;
    case 0x00: // standard, device, host-to-device
        if (request == TUSB_REQ_SET_ADDRESS) {
            // The new address applies after the status stage; the handler switches.
            token_table(j2.tok_next, (uint8_t)(value & 0x7f));
            const uint32_t irq = save_and_disable_interrupts();
            if (j2.setup_seq == seq) {
                j2.addr_next = (uint8_t)(value & 0x7f);
                j2.addr_pending = 1;
            }
            restore_interrupts(irq);
            result = control_status();
            handled = true;
        } else if (request == TUSB_REQ_SET_CONFIGURATION && value <= 1) {
            set_configuration((uint8_t)value);
            result = control_status();
            handled = true;
        } else if (request == TUSB_REQ_SET_FEATURE || request == TUSB_REQ_CLEAR_FEATURE) {
            result = control_status();
            handled = true;
        }
        break;
    case 0x81: // standard, interface, device-to-host
        if (request == TUSB_REQ_GET_DESCRIPTOR) {
            const uint8_t kind = (uint8_t)(value >> 8);
            if (kind == HID_DESC_TYPE_REPORT) data = j2_desc_hid_report(index, &len);
            else if (kind == HID_DESC_TYPE_HID) data = j2_desc_hid(index, &len);
        } else if (request == TUSB_REQ_GET_STATUS && index < J2_ITF_COUNT) {
            ctrl.scratch[0] = ctrl.scratch[1] = 0;
            data = ctrl.scratch; len = 2;
        } else if (request == TUSB_REQ_GET_INTERFACE && index < J2_ITF_COUNT) {
            ctrl.scratch[0] = 0;
            data = ctrl.scratch; len = 1;
        }
        break;
    case 0x01: // standard, interface, host-to-device
        if (request == TUSB_REQ_SET_INTERFACE && index < J2_ITF_COUNT && value == 0) {
            result = control_status();
            handled = true;
        }
        break;
    case 0x82: // standard, endpoint, device-to-host
        if (request == TUSB_REQ_GET_STATUS) {
            const unsigned ep = index & 0x0f;
            ctrl.scratch[0] = (ep < J2_EP_COUNT && ep && in_ep[ep].stalled) ? 1 : 0;
            ctrl.scratch[1] = 0;
            data = ctrl.scratch; len = 2;
        }
        break;
    case 0x02: // standard, endpoint, host-to-device
        if ((request == TUSB_REQ_CLEAR_FEATURE || request == TUSB_REQ_SET_FEATURE) && value == 0) {
            const unsigned ep = index & 0x0f;
            if (ep && ep < J2_EP_COUNT) {
                const uint32_t irq = save_and_disable_interrupts();
                in_ep[ep].armed = 0;
                in_ep[ep].toggle = 0;
                ep_set_stalled(ep, request == TUSB_REQ_SET_FEATURE);
                restore_interrupts(irq);
            }
            result = control_status();
            handled = true;
        }
        break;
    case 0xa1: // class, interface, device-to-host
        if (index >= J2_ITF_COUNT) break;
        if (request == HID_REQ_CONTROL_GET_REPORT) {
            memset(ctrl.scratch, 0, sizeof(ctrl.scratch));
            data = ctrl.scratch; len = j2_report_size(index);
        } else if (request == HID_REQ_CONTROL_GET_IDLE) {
            ctrl.scratch[0] = ctrl.idle[index];
            data = ctrl.scratch; len = 1;
        } else if (request == HID_REQ_CONTROL_GET_PROTOCOL) {
            ctrl.scratch[0] = ctrl.protocol[index];
            data = ctrl.scratch; len = 1;
        }
        break;
    case 0x21: // class, interface, host-to-device
        if (index >= J2_ITF_COUNT) break;
        if (request == HID_REQ_CONTROL_SET_IDLE) {
            ctrl.idle[index] = (uint8_t)(value >> 8);
            result = control_status();
            handled = true;
        } else if (request == HID_REQ_CONTROL_SET_PROTOCOL) {
            ctrl.protocol[index] = (uint8_t)value;
            result = control_status();
            handled = true;
        } else if (request == HID_REQ_CONTROL_SET_REPORT) {
            if (length == 0) {
                result = control_status();
                handled = true;
            } else if (length <= sizeof(j2.ep0_out)) {
                // The handler accepts the data by itself; answer when it is here.
                ctrl.out_pending = true;
                result = J2_SETUP_OUT_DATA;
                handled = true;
            }
        }
        break;
    default:
        break;
    }

    if (!handled) {
        if (data) result = control_in(data, len, length);
        else result = control_stall();
    }
    j2_setup_trace_cb(s, result);
}

static void handle_out_data(void) {
    // The data stage of SET_REPORT has arrived.
    uint8_t data[sizeof(j2.ep0_out)];
    const uint32_t irq = save_and_disable_interrupts();
    const bool current = j2.setup_seq == ctrl.seq && j2.ep0_out_ready;
    const unsigned len = j2.ep0_out_len;
    if (current) {
        memcpy(data, j2.ep0_out, len);
        j2.ep0_out_ready = 0;
    }
    restore_interrupts(irq);
    ctrl.out_pending = false;
    if (!current) return;
    const uint16_t index = (uint16_t)(j2.setup[4] | j2.setup[5] << 8);
    if (index == J2_ITF_VENDOR) j2_vendor_command_cb(data, len);
    else if (index == J2_ITF_KEYBOARD && len) j2_keyboard_leds_cb(data[0]);
    control_status();
}

void j2_task(void) {
    if (!j2.init_ok || !j2.attached) return;

    // Bus reset: both lines low (SE0) for more than 2.5 ms. The inputs are
    // inverted, so SE0 reads as both bits set. An end of packet is also SE0 but
    // lasts two bit times, far too short to be seen twice in a row here.
    const bool se0 = (sio_hw->gpio_in & LINE_MASK) == LINE_MASK;
    const uint32_t now = time_us_32();
    if (!se0) {
        se0_seen = false;
        in_reset = false;
    } else if (!se0_seen) {
        se0_seen = true;
        se0_since = now;
    } else if (!in_reset && (uint32_t)(now - se0_since) >= 2500) {
        in_reset = true;
        device_reset();
        ++j2_stats.bus_resets;
    }
    if (in_reset) return;

    if (j2.setup_seq != ctrl.seq) handle_setup();
    if (ctrl.out_pending && j2.ep0_out_ready) handle_out_data();
    control_in_continue();
}

bool j2_configured(void) { return j2.attached && !in_reset && ctrl.config != 0; }
uint8_t j2_address(void) { return j2.addr; }
bool j2_attached(void) { return j2.attached; }

bool j2_report_busy(unsigned ep) {
    return ep == 0 || ep >= J2_EP_COUNT || !j2_configured() || in_ep[ep].armed || in_ep[ep].stalled;
}

bool j2_report(unsigned ep, const uint8_t *data, unsigned len) {
    if (j2_report_busy(ep) || len > 64) return false;
    in_ep_t *const e = &in_ep[ep];
    e->enc_len = encode_packet(e->enc, e->toggle, data, len);
    e->done = 0;
    e->armed = 1;
    return true;
}

uint32_t j2_reports_sent(unsigned ep) { return ep < J2_EP_COUNT ? in_ep[ep].sent : 0; }

void j2_stats_reset(void) {
    const uint32_t irq = save_and_disable_interrupts();
    memset((void *)&j2_stats, 0, sizeof(j2_stats));
    restore_interrupts(irq);
}

void j2_attach(bool on) {
    if (!j2.init_ok || on == j2.attached) return;
    if (on) {
        se0_seen = in_reset = false;
        device_reset();
        j2.attached = true;
        gpio_put(PIN_J2_PULLUP, 1);
        gpio_set_dir(PIN_J2_PULLUP, GPIO_OUT);
    } else {
        gpio_set_dir(PIN_J2_PULLUP, GPIO_IN);
        j2.attached = false;
        device_reset();
    }
}

void j2_init(void) {
    PIO const pio = J2_PIO;
    j2_stats_reset();
    j2_trace_hold = J2_TRACE_ON_ABORT;

    // D+ pull-up off: not attached yet.
    gpio_init(PIN_J2_PULLUP);
    gpio_set_dir(PIN_J2_PULLUP, GPIO_IN);
    gpio_disable_pulls(PIN_J2_PULLUP);

    pio_usb_configuration_t config = PIO_USB_DEFAULT_CONFIG;
    config.pin_dp = PIN_J2_DP;
    config.pinout = PIO_USB_PINOUT_DMDP; // D- is the pin below D+
    config.pio_tx_num = J2_PIO_NUM;
    config.pio_rx_num = J2_PIO_NUM;
    config.sm_tx = J2_SM_TX;
    config.sm_rx = J2_SM_RX;
    config.sm_eop = J2_SM_EOP;
    config.tx_ch = J2_DMA_CH;
    // Loads the three PIO programs, sets up the pins and the DMA channel. The
    // edge detector starts at "irq wait EOP", so nothing is received until the
    // first RX_REARM.
    pio_usb_bus_init(&j2.pp, &config, &j2.root);
    gpio_disable_pulls(PIN_J2_DP); // the external 1.5 kOhm on GPIO2 is the pull-up
    pio_sm_set_jmp_pin(pio, J2_SM_RX, PIN_J2_DP);
    pio_sm_set_enabled(pio, J2_SM_RX, false);
    pio_sm_set_clkdiv_int_frac(pio, J2_SM_RX, 1, 0);
    pio_sm_set_enabled(pio, J2_SM_RX, true);
    pio_sm_set_jmp_pin(pio, J2_SM_EOP, PIN_J2_DM);
    pio_sm_set_in_pins(pio, J2_SM_EOP, PIN_J2_DP);
    pio_usb_bus_prepare_receive(&j2.pp);
    // Second instruction of the edge detector: "wait for the start of a packet".
    j2.eop_start_instr = pio_encode_jmp(j2.pp.offset_eop + 1);

    encode_handshake(j2.ack_w, USB_PID_ACK);
    encode_handshake(j2.nak_w, USB_PID_NAK);
    encode_handshake(j2.stall_w, USB_PID_STALL);
    uint32_t table[J2_EP_COUNT];
    token_table(table, 0);
    for (unsigned n = 0; n < J2_EP_COUNT; ++n) {
        in_ep[n].enc = enc_buffer[n];
        in_ep[n].tok = table[n];
        in_ep[n].handshake = j2.nak_w;
    }

    // j2_front.S has the PIO block, the state machines, the DMA channel and
    // these instruction words written into it.
    j2.init_ok = j2.pp.tx_start_instr == TX_START_INSTR && j2.pp.rx_reset_instr2 == RX_SET_X_INSTR &&
                 j2.pp.pio_usb_tx == pio && j2.pp.pio_usb_rx == pio && j2.pp.offset_tx == 0 &&
                 j2.pp.offset_rx == J2_RX_PROGRAM_OFFSET;
    if (!j2.init_ok) return;

    pio_set_irq0_source_enabled(pio, (enum pio_interrupt_source)(pis_interrupt0 + IRQ_RX_START), true);
    irq_set_exclusive_handler(J2_IRQ, j2_isr);
    irq_set_priority(J2_IRQ, PICO_HIGHEST_IRQ_PRIORITY);
    irq_set_enabled(J2_IRQ, true);
}
