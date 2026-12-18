# The Pico SDK uses Python for one step on the RP2040: the checksum of the boot code
# (src/rp2040/boot_stage2). This file answers its find_package(Python3) with CMake running
# pad_checksum.cmake instead, so building needs no Python and the SDK stays unchanged.
set(Python3_EXECUTABLE "${CMAKE_COMMAND};-P;${CMAKE_CURRENT_LIST_DIR}/pad_checksum.cmake;--")
set(Python3_FOUND TRUE)
set(Python3_Interpreter_FOUND TRUE)
