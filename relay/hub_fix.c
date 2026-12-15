// Two fixes for USB devices behind the on-board hub, taken from the factory firmware
// (hub_debounce.c there). The linker sends every call of tuh_control_xfer to
// __wrap_tuh_control_xfer below (-Wl,--wrap in CMakeLists.txt).
//
// 1. Wait 400 ms before the hub driver resets a newly connected port. TinyUSB resets the port
//    right after it sees a connection, without the attach debounce USB 2.0 asks for. Some
//    devices then never answer (seen on a Logitech PRO keyboard: a reset that started less
//    than about 63 ms after power-on was ignored).
// 2. Repeat a control transfer that failed, up to 8 times. Behind the CH334F hub, about one
//    request in three to a Logitech G403 receiver got no answer, and TinyUSB gives up the
//    whole device after one failed request.
#include "tusb.h"
#include "host/hub.h"

enum { DEBOUNCE_MS = 400, RETRY_MAX = 8 };
enum { REQUEST_TYPE_HUB_PORT = 0x23, REQUEST_TYPE_INTERFACE_IN = 0x81 };

bool __real_tuh_control_xfer(tuh_xfer_t *xfer);

// The transfer in flight (TinyUSB sends one control transfer at a time).
static struct {
    tusb_control_request_t setup;
    uint8_t daddr, ep_addr, retries;
    uint8_t *buffer;
    tuh_xfer_cb_t complete_cb;
    uintptr_t user_data;
} saved;

static bool submit_saved(void);

static void retry_cb(tuh_xfer_t *xfer) {
    if (xfer->result == XFER_RESULT_FAILED && saved.retries < RETRY_MAX) {
        ++saved.retries;
        if (submit_saved()) return;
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

// The hub driver's own port reset carries no user data.
static bool is_hub_port_reset(const tuh_xfer_t *xfer) {
    return xfer->setup && xfer->user_data == 0 && xfer->setup->bmRequestType == REQUEST_TYPE_HUB_PORT &&
           xfer->setup->bRequest == HUB_REQUEST_SET_FEATURE && xfer->setup->wValue == HUB_FEATURE_PORT_RESET;
}

bool __wrap_tuh_control_xfer(tuh_xfer_t *xfer) {
    if (is_hub_port_reset(xfer)) tusb_time_delay_ms_api(DEBOUNCE_MS);
    if (!xfer->complete_cb || !xfer->setup) return __real_tuh_control_xfer(xfer);
    tuh_xfer_t wrapped = *xfer;
    const tusb_control_request_t setup = *xfer->setup;
    typeof(saved) previous = saved;
    saved.setup = setup;
    saved.daddr = xfer->daddr;
    saved.ep_addr = xfer->ep_addr;
    saved.buffer = xfer->buffer;
    saved.complete_cb = xfer->complete_cb;
    saved.user_data = xfer->user_data;
    saved.retries = 0;
    wrapped.setup = &saved.setup;
    wrapped.complete_cb = retry_cb;
    if (__real_tuh_control_xfer(&wrapped)) return true;
    saved = previous; // the pipe was busy; nothing was sent
    return false;
}

// TinyUSB reads the HID report descriptor through a call inside usbh.c that --wrap cannot
// reach, so the same request is built here and sent through the retrying function above.
bool __wrap_tuh_descriptor_get_hid_report(uint8_t daddr, uint8_t itf_num, uint8_t desc_type, uint8_t index,
                                          void *buffer, uint16_t len, tuh_xfer_cb_t complete_cb,
                                          uintptr_t user_data) {
    const tusb_control_request_t request = {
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
