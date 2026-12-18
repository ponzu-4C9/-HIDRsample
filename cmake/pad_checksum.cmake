# Pads a boot stage 2 binary to 252 bytes, appends its checksum and writes the 256 bytes as assembly.
#
# This replaces the SDK's Python script "pad_checksum" (called there with "-s 0xffffffff"), so that
# building does not need Python. For the same input it writes the same file, byte for byte.
# FindPython3.cmake next to this file makes the SDK call it as
#   cmake -P pad_checksum.cmake -- <ignored...> <binary in> <assembly out>

cmake_minimum_required(VERSION 3.15)

if(NOT DEFINED IFILE)
    math(EXPR in "${CMAKE_ARGC} - 2")
    math(EXPR out "${CMAKE_ARGC} - 1")
    set(IFILE "${CMAKE_ARGV${in}}")
    set(OFILE "${CMAKE_ARGV${out}}")
endif()
if(NOT EXISTS "${IFILE}")
    message(FATAL_ERROR "Could not open input file '${IFILE}'")
endif()

set(PADDED_SIZE 256)                    # including the 4-byte checksum
math(EXPR DATA_SIZE "${PADDED_SIZE} - 4")

file(READ "${IFILE}" data HEX)          # two lower-case hex digits per byte
string(LENGTH "${data}" digits)
math(EXPR size "${digits} / 2")
if(size GREATER DATA_SIZE)
    message(FATAL_ERROR "Input file size (${size} bytes) too large for final size (${PADDED_SIZE} bytes)")
endif()
math(EXPR missing "${DATA_SIZE} - ${size}")
string(REPEAT "00" ${missing} padding)
string(APPEND data "${padding}")

# The boot ROM checks a CRC32 with polynomial 0x04C11DB7, start value 0xFFFFFFFF, most significant
# bit first, no final inversion. The Python script gets the same value from zlib's bit-reversed
# CRC32 by reversing the bits of every input byte and of the result.
set(crc 0xFFFFFFFF)
math(EXPR last "${DATA_SIZE} - 1")
foreach(index RANGE ${last})
    math(EXPR position "${index} * 2")
    string(SUBSTRING "${data}" ${position} 2 byte)
    math(EXPR crc "${crc} ^ (0x${byte} << 24)")
    foreach(bit RANGE 7)
        math(EXPR crc "((${crc} << 1) ^ ((${crc} >> 31) * 0x04C11DB7)) & 0xFFFFFFFF")
    endforeach()
endforeach()

# Append the checksum, least significant byte first.
set(HEX_DIGITS "0123456789abcdef")
foreach(shift 0 8 16 24)
    math(EXPR high "(${crc} >> (${shift} + 4)) & 15")
    math(EXPR low "(${crc} >> ${shift}) & 15")
    string(SUBSTRING "${HEX_DIGITS}" ${high} 1 high)
    string(SUBSTRING "${HEX_DIGITS}" ${low} 1 low)
    string(APPEND data "${high}${low}")
endforeach()

set(text "// Padded and checksummed version of: ${IFILE}\n\n.cpu cortex-m0plus\n.thumb\n\n.section .boot2, \"ax\"\n\n")
math(EXPR last_line "${PADDED_SIZE} / 16 - 1")
foreach(line RANGE ${last_line})
    set(bytes "")
    foreach(column RANGE 15)
        math(EXPR position "(${line} * 16 + ${column}) * 2")
        string(SUBSTRING "${data}" ${position} 2 byte)
        list(APPEND bytes "0x${byte}")
    endforeach()
    list(JOIN bytes ", " joined)
    string(APPEND text ".byte ${joined}\n")
endforeach()
file(WRITE "${OFILE}" "${text}")
