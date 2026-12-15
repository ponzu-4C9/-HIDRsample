// TinyUSB settings. Device = port 1 (J1, RP2040 built-in USB). Host = ports 3 and 4
// (PIO USB on GPIO16/17, behind the CH334F hub). Same values as the factory firmware.
#ifndef RELAY_TUSB_CONFIG_H
#define RELAY_TUSB_CONFIG_H
#define CFG_TUSB_MCU OPT_MCU_RP2040
#define CFG_TUSB_OS OPT_OS_PICO
#define CFG_TUSB_DEBUG 0

#define CFG_TUH_ENABLED 1
#define CFG_TUH_RPI_PIO_USB 1          // host runs on PIO, not on the built-in USB
#define CFG_TUH_ENUMERATION_BUFSIZE 2048
#define CFG_TUH_HUB 2                  // the on-board hub counts as one
#define CFG_TUH_DEVICE_MAX 4
#define CFG_TUH_HID 8
#define CFG_TUH_HID_EPIN_BUFSIZE 64
#define CFG_TUH_HID_EPOUT_BUFSIZE 64

#define CFG_TUD_ENABLED 1
#define CFG_TUD_MAX_SPEED OPT_MODE_FULL_SPEED
#define CFG_TUD_ENDPOINT0_SIZE 64
#define CFG_TUD_HID 2                  // instance 0 = keyboard, 1 = mouse
#define CFG_TUD_HID_EP_BUFSIZE 16
#define CFG_TUD_CDC 1                  // serial port for the "bootsel" command
#define CFG_TUD_CDC_RX_BUFSIZE 256
#define CFG_TUD_CDC_TX_BUFSIZE 256
#define CFG_TUD_CDC_EP_BUFSIZE 64
#define CFG_TUD_MSC 0
#define CFG_TUD_MIDI 0
#define CFG_TUD_VENDOR 0
#endif
