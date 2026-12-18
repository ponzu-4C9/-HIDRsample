// HID_spf V2 pin assignment (設計方針_v2.md, chapter 7).
#ifndef GATE_D_PINS_H
#define GATE_D_PINS_H
enum {
    PIN_J2_DM = 0,            // J2 "CTRL" D- (PIO USB device)
    PIN_J2_DP = 1,            // J2 "CTRL" D+
    PIN_J2_PULLUP = 2,        // R45 1.5 kOhm to D+: drive high to attach, float to detach
    PIN_HUB_PWREN_N = 5,
    PIN_USB_OC_N = 6,
    PIN_HUB_RESET_ASSERT = 7, // high holds the CH334F hub in reset
    PIN_KEY_SW_N = 9,         // SW3 key switch to GND
    PIN_EXT_SW_N = 10,        // J5 external switch
    PIN_PIO_DP = 16,          // hub upstream D+ (PIO USB host)
    PIN_PIO_DM = 17,
    PIN_LED_RED = 18,
    PIN_LED_GREEN1 = 19,
    PIN_LED_GREEN2 = 20,
    PIN_ADC_VBUS_HID = 26,    // ADC0: J1 5 V through 10k/15k
    PIN_ADC_VBUS_CTRL = 27,   // ADC1: J2 5 V
    PIN_ADC_5V_SYS = 28,      // ADC2: 5V_SYS
};
#endif
