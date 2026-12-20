# HIDRsample

Firmware for the **HID_spf V2** board (RP2040, USB keyboard/mouse pass-through), to start
new firmware from.

HID_spf V2 は、マウスやキーボードと PC の間に挟む USB 基板です。AI に作業を頼むときは、このリポジトリと
回路の説明ファイル（`HID_spf_v2_circuit_for_AI.md`）を渡してください。

## For an AI working on this board

- Read `HID_spf_v2_circuit_for_AI.md` first. Its main rule: do everything you can from the PC,
  check the firmware from its serial log, and ask the user to touch the board only at the end.
- Use PowerShell on the user's PC. Do not ask the user to install Python (or anything else)
  unless there is no other way. Building, writing and controlling the board need only Windows
  and the downloads below.
- Use the case names with the user: ports 1 to 4 (J1 to J4), the B button (SW1), the R button
  (SW2), the keyboard switch (SW3), the white socket (J5).

## Folders

One firmware, `gate_d`, with an optional part for mouse control. Change a copy of it.

| Folder | What it is |
|---|---|
| `firmware/` | `gate_d` 0.2.1. Ports 1 and 2 look like a plain boot keyboard and boot mouse (port 1 also has the serial port); the IDs and names are placeholders in `usb_identity.h`. Passes keyboards and mice on ports 3 and 4 to the PC on port 1 or port 2; the keyboard switch picks the port. Serial commands `status`, `bootsel` and `hubreset` on port 1. When the hub of ports 3 and 4 stops answering, the firmware resets it and the keyboard and mouse connect again within 2 to 5 seconds (`hub_recover.c`). Port 2 is a USB device made in software (`j2_device.c`, `j2_front.S`), the hardest part of this board: reuse it, do not rewrite it. Run on the board: ports 1 to 4 for 60 minutes, no lost report (one PC, version 0.2.0); the hub reset with failures made on purpose (`mouse_v2` build). |
| `mouse_v2/` | Built in with `-DMOUSE_V2=ON` (output `mouse_v2.uf2`): the PC on port 1 moves the mouse through the serial port. Command format and a PowerShell example in its `README.md`. Run on the board. |
| `python/` | Optional Python library for the same commands. |
| `third_party/Pico-PIO-USB/` | USB host library for ports 3 and 4: version 0.7.2 with fixes for this board (`UPSTREAM.md`). Use this copy, not the original. |
| `cmake/` | Lets the Pico SDK build without Python (it used Python only for the boot code checksum). |

## Building

The script downloads the tools from their official sites into one folder; nothing is installed
into Windows. Use a folder whose path has only ASCII letters (the Arm compiler fails to link in
a folder with Japanese characters). About 400 MB; archives are checked against their SHA-256.
Running it again skips what is already there.

```powershell
$W = 'C:/HID_spf'
$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue'
New-Item -ItemType Directory -Force "$W/dl", "$W/tools" | Out-Null
function Get-Zip($url, $name, $sha) {
  $f = "$W/dl/$name"
  if (-not (Test-Path $f)) { curl.exe -fsSL --retry 3 -o $f $url; if ($LASTEXITCODE) { throw "download failed: $url" } }
  if ($sha -and (Get-FileHash $f -Algorithm SHA256).Hash -ne $sha.ToUpper()) { throw "SHA-256 mismatch: $name" }
  return $f
}
function Expand-To($zip, $dir) { New-Item -ItemType Directory -Force $dir | Out-Null; tar.exe -xf $zip -C $dir; if ($LASTEXITCODE) { throw "extract failed: $zip" } }
$gh = 'https://github.com'
# This repository, the Pico SDK 2.2.0 and the TinyUSB it uses (0.18.0)
Expand-To (Get-Zip "$gh/ponzu-4C9/-HIDRsample/archive/refs/heads/main.zip" 'samples.zip') $W
Expand-To (Get-Zip "$gh/raspberrypi/pico-sdk/archive/refs/tags/2.2.0.zip" 'pico-sdk.zip') "$W/tools"
$tu = 'tinyusb-86ad6e56c1700e85f1c5678607a762cfe3aa2f47'
$z = Get-Zip "$gh/hathach/tinyusb/archive/86ad6e56c1700e85f1c5678607a762cfe3aa2f47.zip" 'tinyusb.zip'
tar.exe -xf $z -C "$W/tools" "$tu/src" "$tu/hw/bsp" "$tu/lib" "$tu/LICENSE"; if ($LASTEXITCODE) { throw 'extract failed: tinyusb' }
Remove-Item -Recurse -Force "$W/tools/pico-sdk-2.2.0/lib/tinyusb"
Move-Item "$W/tools/$tu" "$W/tools/pico-sdk-2.2.0/lib/tinyusb"
# The Arm compiler, pioasm, picotool, CMake and Ninja
Expand-To (Get-Zip 'https://armkeil.blob.core.windows.net/developer/Files/downloads/gnu/14.2.rel1/binrel/arm-gnu-toolchain-14.2.rel1-mingw-w64-i686-arm-none-eabi.zip' 'arm.zip' '6facb152ce431ba9a4517e939ea46f057380f8f1e56b62e8712b3f3b87d994e1') "$W/tools/arm"
Expand-To (Get-Zip "$gh/raspberrypi/pico-sdk-tools/releases/download/v2.2.0-2/pico-sdk-tools-2.2.0-x64-win.zip" 'sdk-tools.zip' '470fb7f8f8d6aa83ab320aead6d7b6166858d984798857bfb2cc53e58e79bd37') "$W/tools"
Expand-To (Get-Zip "$gh/raspberrypi/pico-sdk-tools/releases/download/v2.2.0-2/picotool-2.2.0-a4-x64-win.zip" 'picotool.zip' 'd6ae945f0110c80f493e21f315de312c89c053f240d78b8fbea3985df97b49f5') "$W/tools"
Expand-To (Get-Zip "$gh/Kitware/CMake/releases/download/v4.0.1/cmake-4.0.1-windows-x86_64.zip" 'cmake.zip' '31742b9a264b36897e0c904ab3520baf00a5b5ac5bc801aeede28d0d217eec65') "$W/tools"
Expand-To (Get-Zip "$gh/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip" 'ninja.zip' '07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65') "$W/tools/ninja"
```

Build (`mouse_v2`; leave out `-DMOUSE_V2=ON` for plain `gate_d`):

```powershell
$W = 'C:/HID_spf'; $T = "$W/tools"; $src = "$W/-HIDRsample-main/firmware"; $out = "$W/build/mouse_v2"
& "$T/cmake-4.0.1-windows-x86_64/bin/cmake.exe" -S $src -B $out -G Ninja -DMOUSE_V2=ON -DCMAKE_BUILD_TYPE=Release "-DCMAKE_MAKE_PROGRAM=$T/ninja/ninja.exe" "-DPICO_SDK_PATH=$T/pico-sdk-2.2.0" "-DPICO_TOOLCHAIN_PATH=$T/arm" "-Dpicotool_DIR=$T/picotool" "-Dpioasm_DIR=$T/pioasm"
& "$T/cmake-4.0.1-windows-x86_64/bin/cmake.exe" --build $out
```

For a new firmware, copy `firmware/` to a folder next to it, so that `../third_party`,
`../cmake` and `../mouse_v2` still point to the right place.

## Writing a firmware to the board

The firmware accepts the text `bootsel` and Enter on the serial port of port 1 (USB ID
CAFE:4D11). The board then shows up as the drive `RPI-RP2`; copy the `.uf2` file to it.
Keep this command and the USB IDs in every firmware. The B button does the same; it is the
last resort. PowerShell: section 9.3 of `HID_spf_v2_circuit_for_AI.md`.

CAFE:4D11 and CAFE:4D12 (`firmware/usb_identity.h`) are development IDs. A product that is sold needs its own.

## Licence

MIT (`LICENSE`), except `third_party/Pico-PIO-USB` (its own MIT licence). The Pico SDK and
TinyUSB are not in this repository.
