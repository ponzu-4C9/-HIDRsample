// Two fixes for the USB host side, applied by wrapping TinyUSB's control transfers.
// See hub_debounce.c for the reasons.
#pragma once
#include <stdint.h>

// Wait before the hub driver resets a newly connected port, in ms (0 disables).
// UART command: "predelay <ms>".
extern volatile uint32_t hub_debounce_ms;
// Number of port resets that were delayed.
extern volatile uint32_t hub_debounce_count;
// Control transfers resubmitted after a failure, and those still failed after all retries.
extern volatile uint32_t ctrl_retry_count, ctrl_retry_exhausted;
