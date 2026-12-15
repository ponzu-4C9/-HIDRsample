#pragma once
#include <stdbool.h>
#include <stdint.h>

// Updated only after a USB transaction, never before a time-critical ACK.
typedef struct {
    uint32_t frames, last_us, gap_max_us, gaps_over_1500, busy_max_us;
} pio_usb_diag_frame_t;
typedef struct {
    uint32_t attempts, data, duplicate, nak, stall, error, unarmed;
    uint32_t no_start, bad_crc, short_packet, no_eop;
    uint32_t last_poll_us, poll_gap_max_us;
    uint8_t address, endpoint, interval, reserved;
} pio_usb_diag_ep_t;
typedef struct {
    int16_t bytes;
    uint8_t no_start, crc_ok;
} pio_usb_diag_rx_t;
extern volatile pio_usb_diag_rx_t pio_usb_diag_rx;
// Nonblocking seqlock snapshot; false if the host IRQ is updating the counters.
bool pio_usb_diag_get(unsigned index, pio_usb_diag_frame_t *frame, pio_usb_diag_ep_t *ep);
