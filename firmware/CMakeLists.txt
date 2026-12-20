cmake_minimum_required(VERSION 3.21)
set(PICO_BOARD hid_spf_v2 CACHE STRING "HID_spf V2")
list(APPEND PICO_BOARD_HEADER_DIRS ${CMAKE_CURRENT_LIST_DIR}/boards)
list(PREPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_LIST_DIR}/../cmake)  # build without Python
if(NOT PICO_SDK_PATH)
    set(PICO_SDK_PATH "$ENV{PICO_SDK_PATH}")
endif()
include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(hid_spf_gate_d C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
pico_sdk_init()

# The USB host role uses the same library copy as firmware 1.2.7 for board V1.
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../third_party/Pico-PIO-USB" ${CMAKE_CURRENT_BINARY_DIR}/pio-usb)

set(GATE_D_VERSION "0.2.1" CACHE STRING "Version shown in the log")
# Extra CPU cycles before J2 answers an IN token / acknowledges a DATA packet (timing notes in j2_front.S).
set(J2_IN_NOPS 0 CACHE STRING "Cycles added before an IN token is answered")
set(J2_ACK_NOPS 0 CACHE STRING "Cycles added before a DATA packet is acknowledged")

add_executable(gate_d
    main.c shared.c usb_core.c j1_descriptors.c j2_device.c j2_front.S j2_descriptors.c hub_debounce.c hub_recover.c
    ${PICO_TINYUSB_PATH}/src/portable/raspberrypi/pio_usb/hcd_pio_usb.c)
option(MOUSE_V2 "Enable V1 Python mouse commands on J1 CDC" OFF)
if(MOUSE_V2)
    set(mouse_dir "${CMAKE_CURRENT_LIST_DIR}/../mouse_v2")
    target_sources(gate_d PRIVATE ${mouse_dir}/control.c ${mouse_dir}/mouse_report.c
        ${mouse_dir}/velocity.c ${mouse_dir}/v2.c ${mouse_dir}/telemetry.c)
    target_include_directories(gate_d PRIVATE ${mouse_dir})
    target_compile_definitions(gate_d PRIVATE MOUSE_V2=1)
    set(GATE_D_VERSION "1.3.2-v2")
    set_target_properties(gate_d PROPERTIES OUTPUT_NAME mouse_v2)
    option(V2_PROFILE "Cycle counts and timing histograms behind the \"prof\" command" OFF)
    if(V2_PROFILE)
        target_compile_definitions(gate_d PRIVATE V2_PROFILE=1)
    endif()

    # On-board check of velocity.c against the plain float version it came from:
    # -DV2_SELFTEST_DIR=<folder with selftest.c and velocity_reference.c>.
    set(V2_SELFTEST_DIR "" CACHE PATH "Folder with selftest.c and velocity_reference.c; empty = no self test")
    if(V2_SELFTEST_DIR)
        target_sources(gate_d PRIVATE ${V2_SELFTEST_DIR}/selftest.c ${V2_SELFTEST_DIR}/velocity_reference.c)
        target_compile_definitions(gate_d PRIVATE V2_SELFTEST=1)
    endif()

    # Link the code of the two main loops into RAM. Code in flash is read through
    # a 16 KB cache; a miss costs over 100 CPU cycles per 8 bytes on this board
    # (flash clock = system clock / 4), and a command from the PC runs code that
    # is not in the cache. The list names source files; everything else (start-up,
    # USB enumeration, printf) stays in flash.
    option(V2_RAM_LOOPS "Run the main loops from RAM" ON)
    if(V2_RAM_LOOPS)
        set(ram_sources
            usb_core.c shared.c main.c j2_device.c hub_recover.c
            control.c velocity.c v2.c mouse_report.c telemetry.c
            usbd.c cdc_device.c hid_device.c tusb_fifo.c tusb.c dcd_rp2040.c rp2040_usb.c
            usbh.c hid_host.c hcd_pio_usb.c pio_usb_host.c pio_usb.c
            time.c timer.c mutex.c lock_core.c)
        set(ram_patterns "")
        foreach(name ${ram_sources})
            string(APPEND ram_patterns " */${name}.obj")
        endforeach()
        # The SDK's linker script already keeps libgcc and libm out of flash; add to that list.
        file(READ "${PICO_SDK_PATH}/src/rp2_common/pico_crt0/rp2040/memmap_default.ld" linker_script)
        string(REPLACE "*libm.a:)" "*libm.a:${ram_patterns})" linker_script_ram "${linker_script}")
        if(linker_script_ram STREQUAL linker_script)
            message(FATAL_ERROR "memmap_default.ld of this SDK has no '*libm.a:)' list to extend")
        endif()
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/memmap_ram_loops.ld" "${linker_script_ram}")
        pico_set_linker_script(gate_d "${CMAKE_CURRENT_BINARY_DIR}/memmap_ram_loops.ld")
        # The SDK's float, divide, memcpy and 64-bit helpers that these files call.
        target_compile_definitions(gate_d PRIVATE
            PICO_FLOAT_IN_RAM=1 PICO_DIVIDER_IN_RAM=1 PICO_MEM_IN_RAM=1 PICO_INT64_OPS_IN_RAM=1)
    endif()
endif()
target_include_directories(gate_d PRIVATE ${CMAKE_CURRENT_LIST_DIR})
target_compile_definitions(gate_d PRIVATE
    PIO_USB_USE_TINYUSB
    GATE_D_VERSION="${GATE_D_VERSION}"
    J2_IN_NOPS=${J2_IN_NOPS}
    J2_ACK_NOPS=${J2_ACK_NOPS}
    # Core 0 must not take timer interrupts: sleeps busy-wait instead.
    PICO_TIME_DEFAULT_ALARM_POOL_DISABLED=1
    PICO_STACK_SIZE=0x1000)
target_compile_options(gate_d PRIVATE -Wall -Wextra -Werror)
target_link_libraries(gate_d PRIVATE pico_stdlib pico_unique_id pico_multicore pico_bootrom
    hardware_adc hardware_clocks hardware_dma hardware_pio hardware_watchdog
    pico_pio_usb tinyusb_device tinyusb_host)
# hub_debounce.c: wait before a hub port reset, retry failed control transfers.
# hub_recover.c: reset the hub when it stops answering.
target_link_options(gate_d PRIVATE -Wl,--wrap=tuh_control_xfer -Wl,--wrap=tuh_descriptor_get_hid_report
    -Wl,--wrap=hub_xfer_cb)
pico_enable_stdio_usb(gate_d 0)
pico_enable_stdio_uart(gate_d 0)
pico_set_program_name(gate_d "HID_spf V2 gate D test")
pico_set_program_version(gate_d "${GATE_D_VERSION}")
pico_add_extra_outputs(gate_d)
