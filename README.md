# HIDRsample

Firmware samples for the **HID_spf V2** board (Raspberry Pi RP2040, USB keyboard/mouse
pass-through). Each folder is one firmware for one use. Start a new firmware by copying the
folder that is closest to what you want.

HID_spf V2 は、マウスやキーボードと PC の間に挟む USB 基板です。このリポジトリには、用途ごとのファームウェアを
1 つずつフォルダーに分けて入れています。AI に作業を頼むときは、このリポジトリと回路の説明ファイル
（`HID_spf_v2_circuit_for_AI.md`）を渡してください。

## For an AI working on this board

Read the circuit description `HID_spf_v2_circuit_for_AI.md` first (it comes with the board).
Its first section is the main rule: do everything you can from the PC, check the firmware
from its serial log, and ask the user to touch the board only at the very end.

The names on the case are not the names in the code: ports 1 to 4 are J1 to J4, the B button is
SW1 (BOOTSEL), the R button is SW2 (RUN), the keyboard switch is SW3 and the white socket is J5.
Use the case names when you talk to the user.

## Folders

| Folder | Firmware | Status |
|---|---|---|
| `relay/` | A keyboard or mouse on port 3 or 4 reaches the PC on port 1 unchanged. Serial commands `status` and `bootsel`. The simplest start. | Builds without warnings. Not yet run on the board. |
| `python_mouse/firmware/` | Default build: the factory firmware (`gate_d` 0.2.0). Passes keyboards and mice to the PC on port 1 or port 2; the keyboard switch moves the output between them. Contains the USB device on port 2 (`j2_device.c`, `j2_front.S`), which is the hardest part of this board. | Run on the board: 60 minutes with ports 1, 2, 3 and 4 in use, no lost report (one PC). |
| `python_mouse/` with `-DMOUSE_V2=ON` | The factory firmware plus mouse control from Python on the PC (`mouse_v2/`, library in `python/`). Output `mouse_v2.uf2`, version 1.3.1-v2. See `mouse_v2/README.md`. | Run on the board (records in the developer's repository). |
| `third_party/Pico-PIO-USB/` | USB host library used by all of the above. Version 0.7.2 with local changes; see its `UPSTREAM.md` (MIT licence). | |

Some README files under `python_mouse/` still mention paths of the developer's own repository
(`verification/...`, `experiments/...`). Those files are not part of this repository.

## Building

Needed: the Raspberry Pi Pico SDK 2.2.0 (it contains TinyUSB 0.18.0), the Arm GNU Toolchain,
CMake and Ninja. The HID_spf development kit has all of them in `tools/`; without it, download
them from their official sites. The folder of this repository and of the tools must have only
ASCII letters in its name: the Arm toolchain fails to link in a folder with Japanese characters.

```powershell
$T = 'C:/HID_spf_kit/tools'      # the kit's tools folder
$R = 'C:/HIDRsample'             # this repository
& "$T/cmake/bin/cmake.exe" -S "$R/relay" -B "$R/build/relay" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_MAKE_PROGRAM=$T/ninja/ninja.exe" "-DPICO_SDK_PATH=$T/pico-sdk" "-DPICO_TOOLCHAIN_PATH=$T/arm-gnu-toolchain" "-Dpicotool_DIR=$T/picotool" "-Dpioasm_DIR=$T/pioasm"
& "$T/cmake/bin/cmake.exe" --build "$R/build/relay"
```

Use `-S "$R/python_mouse/firmware"` for the factory firmware, and add `-DMOUSE_V2=ON` for the
Python-controlled one. Each was built this way on 2026-12-15 without warnings.

## Writing a firmware to the board

Send `bootsel` and Enter to the serial port the PC on port 1 sees (USB ID CAFE:4D11); the board
shows up as the drive `RPI-RP2`; copy the `.uf2` file to it. The relay sample and the factory
firmware have this command in their source; the Python-controlled build reads the same text
commands next to its binary protocol. Keep the command, and the USB IDs CAFE:4D11, in any
firmware made from these.
The B button does the same, and is the last resort.

The USB IDs CAFE:4D11 and CAFE:4D12 are development values. A product that is sold needs its own.

## Licence

MIT (`LICENSE`), except `third_party/Pico-PIO-USB`, which keeps its own MIT licence
(`third_party/Pico-PIO-USB/LICENSE`). The Pico SDK and TinyUSB are not in this repository.
