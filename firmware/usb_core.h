#ifndef GATE_D_USB_CORE_H
#define GATE_D_USB_CORE_H
#include <stdint.h>

// Entry point of core 1: J1 device, USB host, console. Never returns.
void usb_core_main(void);
// Text to the J1 serial port (core 1 only; core 0 uses log0_printf).
void con_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
// Restart with the given MODE_* bits, or into the ROM boot loader.
void usb_core_reboot(uint32_t mode) __attribute__((noreturn));
void usb_core_bootsel(void) __attribute__((noreturn));

// The start-up mode survives a restart in the watchdog scratch registers (main.c).
void mode_store(uint32_t mode);
#endif
