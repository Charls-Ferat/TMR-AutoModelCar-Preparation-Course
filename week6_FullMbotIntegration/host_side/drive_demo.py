#!/usr/bin/env python3
"""Drives the MBot from the PC over the USB cable: plays a list of moves as steering packets.

    pip install pyserial
    python3 drive_course.py --port /dev/ttyUSB0          (Windows: --port COM3)
    python3 drive_course.py --dry-run                    (prints the plan, sends nothing)

Packet: [0xAA][speed uint8][steer int8][flags][CRC = XOR of the first 4 bytes], 115200 baud.
Steer -40..+40 is full correction; positive turns right. Speed below 60 is raised to 60 by the firmware.
"""
import argparse
import struct
import sys
import time

# ---- edit the course here: (name, seconds, speed 0-255, steer -40..40) ----
# Times are dead reckoning: tune them on your floor, battery level changes them.
COURSE = [
    ("straight",     3.0, 120,   0),
    ("corner right", 1.1, 120,  40),
    ("straight",     2.0, 120,   0),
    ("corner left",  1.1, 120, -40),
    ("straight",     3.0, 120,   0),
]

RATE_HZ = 20


def packet(speed, steer, flags=0):
    body = struct.pack("<BBbB", 0xAA, speed, steer, flags)
    crc = 0
    for b in body:
        crc ^= b
    return body + bytes([crc])


def send_for(port, seconds, speed, steer):
    end = time.monotonic() + seconds
    next_tick = time.monotonic()
    while time.monotonic() < end:
        port.write(packet(speed, steer))
        port.read(port.in_waiting)  # the firmware prints text back; discard it
        next_tick += 1 / RATE_HZ
        time.sleep(max(0, next_tick - time.monotonic()))


parser = argparse.ArgumentParser()
parser.add_argument("--port", default="/dev/ttyUSB0")
parser.add_argument("--baud", type=int, default=115200)
parser.add_argument("--dry-run", action="store_true")
args = parser.parse_args()

total = sum(seconds for _, seconds, _, _ in COURSE)
for name, seconds, speed, steer in COURSE:
    print(f"{name:14s} {seconds:4.1f} s  speed {speed:3d}  steer {steer:+3d}")
print(f"total {total:.1f} s")
if args.dry_run:
    sys.exit()

import serial  # noqa: E402

port = serial.Serial(args.port, args.baud, timeout=0)
time.sleep(2.5)  # opening the port resets the Arduino Mega; wait for it to boot
try:
    input("Wheels clear? Press Enter to start. Ctrl+C stops at any time.")
    for name, seconds, speed, steer in COURSE:
        print(">", name)
        send_for(port, seconds, speed, steer)
    print("finished")
except KeyboardInterrupt:
    print("stopped")
finally:
    send_for(port, 1.0, 0, 0)
    port.close()
