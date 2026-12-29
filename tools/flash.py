"""
Flashes every badge that gets connected to the J-Link.
Erases the whole chip, including the files on the badge.

    py -3.12 flash.py [merged.hex] [--serial J-LINK]

Uses the .hex next to this script by default. Needs nrfutil device and pylink-square.
"""
import argparse
import subprocess
import sys
import time
import winsound
from pathlib import Path

import pylink

DEVICE = "nRF54LM20A_M33"
FICR_PART = 0x00FFC31C
PARTS = (0x054BC20A, 0x054BC20B)


def open_probe(serial):
    jlink = pylink.JLink()
    jlink.open(serial)
    # open() fails if this comes first
    jlink.disable_dialog_boxes()
    return jlink


def connect(serial):
    jlink = open_probe(serial)
    try:
        jlink.set_tif(pylink.enums.JLinkInterfaces.SWD)
        jlink.connect(DEVICE, speed=4000)
        part = jlink.memory_read32(FICR_PART, 1)[0]
        if part not in PARTS:
            raise RuntimeError(f"not a rev2 badge (part {part:#x})")
    except Exception:
        jlink.close()
        raise
    return jlink


def wait_for_badge(serial, present):
    """Watches the target voltage only."""
    jlink = open_probe(serial)
    try:
        since = time.monotonic()
        while time.monotonic() - since < 0.5:
            if (jlink.hardware_status.voltage > 1500) != present:
                since = time.monotonic()
            time.sleep(0.05)
    finally:
        jlink.close()


def unlock(serial):
    """An interrupted flash leaves the chip without firmware, which locks its debug port."""
    status = subprocess.run(
        ["nrfutil", "device", "protection-get", "--serial-number", str(serial)],
        check=True, capture_output=True, text=True).stdout
    if "status value: All" in status:
        print("Debug port is locked, recovering the chip", flush=True)
        subprocess.run(["nrfutil", "device", "recover", "--serial-number", str(serial)], check=True)


def program(serial, firmware):
    subprocess.run(
        ["nrfutil", "device", "--swd-clock-frequency", "4000", "program", "--serial-number", str(serial),
         "--firmware", str(firmware), "--options",
         "chip_erase_mode=ERASE_ALL,verify=VERIFY_READ,reset=RESET_PIN"],
        check=True)


def find_firmware():
    files = list(Path(__file__).parent.glob("*.hex"))
    if len(files) != 1:
        sys.exit(f"Found {len(files)} .hex files next to the script, pass the one to flash")
    return files[0]


def find_probe():
    serials = [e.SerialNumber for e in pylink.JLink().connected_emulators()]
    if len(serials) != 1:
        sys.exit(f"Found {len(serials)} J-Links {serials}, pick one with --serial")
    return serials[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("firmware", nargs="?", type=Path)
    parser.add_argument("--serial", type=int)
    args = parser.parse_args()
    firmware = args.firmware or find_firmware()
    if not firmware.is_file():
        sys.exit(f"{firmware} does not exist")
    serial = args.serial or find_probe()

    print(f"Flashing {firmware.name} with J-Link {serial}, Ctrl+C to stop")
    count = 0
    swap = True
    while True:
        if swap:
            # also at the start, so a badge that is already connected keeps its files
            print("Disconnect the badge if one is connected", flush=True)
            wait_for_badge(serial, False)
        print("Waiting for a badge", flush=True)
        wait_for_badge(serial, True)
        print("Flashing, keep it connected until the beep", flush=True)
        try:
            unlock(serial)
            connect(serial).close()
            program(serial, firmware)
        except (pylink.errors.JLinkException, subprocess.CalledProcessError, RuntimeError) as e:
            print(f"FAILED, trying again, {e}", flush=True)
            winsound.Beep(400, 600)
            swap = False
            continue
        count += 1
        swap = True
        print(f"Done, {count} flashed", flush=True)
        winsound.Beep(2000, 300)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
