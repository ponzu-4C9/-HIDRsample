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

Nothing needs to be installed into Windows. This PowerShell script downloads this repository
and the tools from their official sites into one folder (`C:/HID_spf`; any folder whose path
has only ASCII letters works: the Arm compiler fails to link in a folder with Japanese
characters). About 400 MB; the compiler and tool archives are checked against their published
SHA-256. Running it again skips what is already downloaded. The same script is in section 10
of `HID_spf_v2_circuit_for_AI.md`.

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
# The samples, the Pico SDK 2.2.0 and the TinyUSB version it uses (0.18.0)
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

Build a sample (here `relay`; for the factory firmware use `python_mouse/firmware`, and add
`-DMOUSE_V2=ON` for the Python-controlled one):

```powershell
$W = 'C:/HID_spf'; $T = "$W/tools"; $src = "$W/-HIDRsample-main/relay"; $out = "$W/build/relay"
& "$T/cmake-4.0.1-windows-x86_64/bin/cmake.exe" -S $src -B $out -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_MAKE_PROGRAM=$T/ninja/ninja.exe" "-DPICO_SDK_PATH=$T/pico-sdk-2.2.0" "-DPICO_TOOLCHAIN_PATH=$T/arm" "-Dpicotool_DIR=$T/picotool" "-Dpioasm_DIR=$T/pioasm"
& "$T/cmake-4.0.1-windows-x86_64/bin/cmake.exe" --build $out
```

For a new firmware, copy a sample folder next to the others, so that its `../third_party`
path still points to the USB library.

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
