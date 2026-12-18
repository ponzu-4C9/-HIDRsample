#ifndef HID_SPF_V2_BOARD_H
#define HID_SPF_V2_BOARD_H

// HID_spf V2: RP2040 + W25Q128JVSIQ (16 MB) + 12 MHz oscillator on XIN.
// GPIO0/1 are the J2 USB data lines, so there is no default UART.
pico_board_cmake_set(PICO_PLATFORM, rp2040)
#define PICO_BOOT_STAGE2_CHOOSE_W25Q080 1
#define PICO_FLASH_SPI_CLKDIV 4
#define PICO_FLASH_SIZE_BYTES (16 * 1024 * 1024)
pico_board_cmake_set_default(PICO_FLASH_SIZE_BYTES, (16 * 1024 * 1024))
#define PICO_RP2040_B0_SUPPORTED 0

#endif
