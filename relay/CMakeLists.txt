# Sample firmware "relay": a keyboard or mouse on port 3 or 4 reaches the PC on port 1 unchanged.
# Build from the kit (see section 9 of HID_spf_v2_circuit_for_AI.md). Output: relay.uf2
cmake_minimum_required(VERSION 3.21)
set(PICO_BOARD hid_spf_v2 CACHE STRING "HID_spf V2")
list(APPEND PICO_BOARD_HEADER_DIRS ${CMAKE_CURRENT_LIST_DIR}/boards)
if(NOT PICO_SDK_PATH)
    set(PICO_SDK_PATH "$ENV{PICO_SDK_PATH}")
endif()
include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(hid_spf_relay C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

# The USB host library (PIO USB): third_party/Pico-PIO-USB in this repository,
# one folder above this one.
set(PIO_USB_PATH "${CMAKE_CURRENT_LIST_DIR}/../third_party/Pico-PIO-USB" CACHE PATH "Pico-PIO-USB folder")
add_subdirectory(${PIO_USB_PATH} ${CMAKE_CURRENT_BINARY_DIR}/pio-usb)

add_executable(relay main.c usb_descriptors.c hub_fix.c
    ${PICO_TINYUSB_PATH}/src/portable/raspberrypi/pio_usb/hcd_pio_usb.c)
target_include_directories(relay PRIVATE ${CMAKE_CURRENT_LIST_DIR})
target_compile_definitions(relay PRIVATE PIO_USB_USE_TINYUSB)
target_compile_options(relay PRIVATE -Wall -Wextra)
target_link_libraries(relay PRIVATE pico_stdlib pico_unique_id pico_multicore pico_bootrom
    hardware_clocks hardware_pio hardware_dma pico_pio_usb tinyusb_device tinyusb_host)
# hub_fix.c replaces two TinyUSB functions through the linker (see the comment there).
target_link_options(relay PRIVATE -Wl,--wrap=tuh_control_xfer -Wl,--wrap=tuh_descriptor_get_hid_report)
pico_enable_stdio_usb(relay 0)
pico_enable_stdio_uart(relay 0)
pico_set_program_name(relay "HID_spf relay sample")
pico_add_extra_outputs(relay)
