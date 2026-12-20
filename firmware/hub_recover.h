// Brings the input ports back when the hub behind them stops answering.
// See hub_recover.c for the reasons.
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum {
    HUB_RECOVER_REQUEST = 1, // a request to the hub got no answer after all retries
    HUB_RECOVER_STATUS,      // reading the hub's "something changed" endpoint failed
    HUB_RECOVER_INPUT,       // a keyboard or mouse stayed silent for 1.5 s without a disconnect
    HUB_RECOVER_COMMAND,     // serial command "hubreset"
};

// Ask for a hub reset. Core 1 only; may be called from TinyUSB callbacks.
void hub_recover_request(unsigned reason);
// Result of one read from a keyboard or mouse (HID instance number of TinyUSB).
void hub_recover_input(uint8_t instance, bool ok);
// Does the reset. Call from the core 1 loop while hub_recover_busy is set.
void hub_recover_task(uint32_t now_ms);

// Not zero while a reset is waiting or running.
extern volatile uint32_t hub_recover_busy;
// Hub resets done so far.
extern volatile uint32_t hub_recover_count;
