// Host control-transfer fixes, linked with --wrap=tuh_control_xfer.
//
// 1. Attach debounce before the hub driver's port reset (ported from 1.0.7
//    hub_diag.c). TinyUSB's hub.c sends SET_FEATURE(PORT_RESET) right after it
//    sees a connection change, without the 100 ms attach debounce USB 2.0 asks
//    for. Some devices (Logitech PRO keyboard, G403 LIGHTSPEED receiver) then
//    never answer at address 0. Measured on the PRO keyboard: a reset that
//    starts less than about 63 ms after power-on is ignored.
// 2. Retry failed control transfers. Behind the CH334F hub roughly one SETUP in
//    three from the G403 receiver gets no handshake. TinyUSB retries only the
//    first descriptor read; a failed SET_IDLE or report-descriptor read aborts
//    the whole configuration. A device must always accept SETUP, so repeating
//    the complete transfer is safe. Only one control transfer is in flight at a
//    time (TinyUSB has a single control pipe), so one saved slot is enough.
//    A request to the hub itself that still fails after all retries means the
//    hub has stopped answering: hub_recover.c then resets the hub.
#include <string.h>
#include "tusb.h"
#include "host/hub.h"
#include "hub_debounce.h"
#include "hub_recover.h"

volatile uint32_t hub_debounce_ms = 400;
volatile uint32_t hub_debounce_count;
volatile uint32_t ctrl_retry_count, ctrl_retry_exhausted;

enum { CTRL_RETRY_MAX = 8 };
enum {
    REQUEST_TYPE_HUB = 0x20,           // host-to-device, class, device (the hub)
    REQUEST_TYPE_HUB_PORT = 0x23,      // host-to-device, class, other (a hub port)
    REQUEST_TYPE_INTERFACE_IN = 0x81,  // device-to-host, standard, interface
};

// The linker renames the original function to __real_* and sends every caller
// to __wrap_* below.
bool __real_tuh_control_xfer(tuh_xfer_t *xfer);

// The control transfer in flight, kept so it can be sent again.
static struct {
    tusb_control_request_t setup;
    uint8_t daddr, ep_addr, retries;
    uint8_t *buffer;
    tuh_xfer_cb_t complete_cb; // the caller's own callback
    uintptr_t user_data;
} saved;

static bool submit_saved(void);

// True for a class request to a hub or to one of its ports, in either direction.
static bool is_hub_request(const tusb_control_request_t *setup) {
    const uint8_t type = setup->bmRequestType & 0x7f;
    return type == REQUEST_TYPE_HUB || type == REQUEST_TYPE_HUB_PORT;
}

// Runs when the transfer finishes. Sends it again after a failure; otherwise
// hands the result to the caller's callback.
static void retry_cb(tuh_xfer_t *xfer) {
    if (xfer->result == XFER_RESULT_FAILED && saved.retries < CTRL_RETRY_MAX) {
        ++saved.retries;
        ++ctrl_retry_count;
        TU_LOG1("CTRL retry %u: %02X %02X addr=%u\r\n", saved.retries, saved.setup.bmRequestType,
                saved.setup.bRequest, saved.daddr);
        if (submit_saved()) return;
    }
    if (xfer->result == XFER_RESULT_FAILED) {
        ++ctrl_retry_exhausted;
        if (is_hub_request(&saved.setup)) hub_recover_request(HUB_RECOVER_REQUEST);
    }
    xfer->complete_cb = saved.complete_cb;
    xfer->user_data = saved.user_data;
    saved.complete_cb(xfer);
}

static bool submit_saved(void) {
    tuh_xfer_t xfer = {
        .daddr = saved.daddr, .ep_addr = saved.ep_addr, .setup = &saved.setup,
        .buffer = saved.buffer, .complete_cb = retry_cb, .user_data = saved.user_data,
    };
    return __real_tuh_control_xfer(&xfer);
}

// True for the port reset that TinyUSB's hub driver sends after a new
// connection. The hub driver passes no user data, which tells its reset apart
// from one requested elsewhere.
static bool is_hub_port_reset(const tuh_xfer_t *xfer) {
    return xfer->setup && xfer->user_data == 0 && xfer->setup->bmRequestType == REQUEST_TYPE_HUB_PORT &&
           xfer->setup->bRequest == HUB_REQUEST_SET_FEATURE && xfer->setup->wValue == HUB_FEATURE_PORT_RESET;
}

bool __wrap_tuh_control_xfer(tuh_xfer_t *xfer) {
    // Fix 1: give the new device time to get ready before it is reset.
    uint32_t delay = hub_debounce_ms;
    if (delay && is_hub_port_reset(xfer)) {
        ++hub_debounce_count;
        TU_LOG1("HUB debounce %lu ms before PORT_RESET port=%u\r\n", (unsigned long)delay, xfer->setup->wIndex);
        tusb_time_delay_ms_api(delay);
    }

    // Fix 2: remember the transfer and put retry_cb in front of the caller's callback.
    // Blocking (callback-less) transfers keep TinyUSB's own handling.
    if (!xfer->complete_cb || !xfer->setup) return __real_tuh_control_xfer(xfer);
    // The pipe may be busy; only take over the saved slot once TinyUSB accepts.
    tuh_xfer_t wrapped = *xfer;
    tusb_control_request_t setup = *xfer->setup;
    wrapped.complete_cb = retry_cb;
    typeof(saved) previous = saved;
    saved.setup = setup;
    saved.daddr = xfer->daddr;
    saved.ep_addr = xfer->ep_addr;
    saved.buffer = xfer->buffer;
    saved.complete_cb = xfer->complete_cb;
    saved.user_data = xfer->user_data;
    saved.retries = 0;
    wrapped.setup = &saved.setup;
    if (__real_tuh_control_xfer(&wrapped)) return true;
    saved = previous;
    return false;
}

// tuh_descriptor_get_hid_report lives in usbh.c and calls tuh_control_xfer
// there, which --wrap cannot reach; hid_host.c calls it across files, so
// rebuild the same request here and send it through the retrying wrapper.
bool __wrap_tuh_descriptor_get_hid_report(uint8_t daddr, uint8_t itf_num, uint8_t desc_type, uint8_t index,
                                          void *buffer, uint16_t len, tuh_xfer_cb_t complete_cb,
                                          uintptr_t user_data) {
    tusb_control_request_t const request = {
        .bmRequestType = REQUEST_TYPE_INTERFACE_IN,
        .bRequest = TUSB_REQ_GET_DESCRIPTOR,
        .wValue = tu_htole16(TU_U16(desc_type, index)),
        .wIndex = tu_htole16((uint16_t)itf_num),
        .wLength = len,
    };
    tuh_xfer_t xfer = {
        .daddr = daddr, .ep_addr = 0, .setup = &request, .buffer = buffer,
        .complete_cb = complete_cb, .user_data = user_data,
    };
    return __wrap_tuh_control_xfer(&xfer);
}
