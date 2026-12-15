"""Write a UF2 to the V2 board running the gate D firmware.

Asks the running firmware for the ROM boot loader ("bootsel" on the J1 serial
port, or the command report on J2 when J1 has no serial port), waits for the
RPI-RP2 drive and copies the file.

usage: python flash.py build/gate_d.uf2
"""
import argparse
import hashlib
import pathlib
import shutil
import string
import sys
import time

import serial
import serial.tools.list_ports

J1_VID, J1_PID = 0xCAFE, 0x4D11


def boot_drive():
    for letter in string.ascii_uppercase:
        info = pathlib.Path(f"{letter}:/INFO_UF2.TXT")
        try:
            if info.is_file() and "RPI-RP2" in info.read_text(errors="replace"):
                return pathlib.Path(f"{letter}:/")
        except OSError:
            pass
    return None


def serial_port():
    ports = [p.device for p in serial.tools.list_ports.comports() if p.vid == J1_VID and p.pid == J1_PID]
    return ports[0] if len(ports) == 1 else None


def wait_for(probe, seconds, what):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        found = probe()
        if found:
            return found
        time.sleep(0.2)
    raise SystemExit(f"timed out waiting for {what}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("uf2", type=pathlib.Path)
    args = parser.parse_args()
    data = args.uf2.read_bytes()
    print(f"{args.uf2} {len(data)} bytes sha256={hashlib.sha256(data).hexdigest()}")

    drive = boot_drive()
    if not drive:
        port = serial_port()
        if port:
            print(f"bootsel via {port}")
            try:
                with serial.Serial(port, 115200, timeout=0.2) as s:
                    s.write(b"\nbootsel\n")
                    time.sleep(0.3)
            except serial.SerialException as error:  # the port vanishes while it is open
                print(f"({error})")
        else:
            import j2cmd  # noqa: PLC0415  (same folder)
            print("bootsel via the J2 command report")
            j2cmd.send(b"GDB\0")
        drive = wait_for(boot_drive, 15, "the RPI-RP2 drive (press SW1 on the board if it does not appear)")
    print(f"copy to {drive}")
    shutil.copyfile(args.uf2, drive / args.uf2.name)
    port = wait_for(serial_port, 15, "the gate D serial port")
    print(f"running, serial port {port}")


if __name__ == "__main__":
    sys.path.insert(0, str(pathlib.Path(__file__).parent))
    main()
