#!/usr/bin/env python3
"""
Stage 0 data capture with no broker, no Wi-Fi, no infrastructure — just USB.

    pip install pyserial
    python3 tools/serial_to_csv.py --port /dev/ttyUSB0 --out bench01.csv

The firmware prints one CSV line per second on the serial port. This reads it,
timestamps each row and writes a file. That is genuinely all you need for the
whole synthetic-source validation campaign; MQTT can wait until Stage 2.

On macOS the port is usually /dev/cu.usbserial-* or /dev/cu.SLAB_USBtoUART.
"""
import argparse
import csv
import sys
from datetime import datetime, timezone

try:
    import serial
except ImportError:
    sys.exit("pip install pyserial")

COLS = ["seq", "ua", "ub", "uc", "ang_a", "ang_b", "ang_c",
        "ia", "ib", "ic", "freq", "k2u", "k0u", "phi2"]


def main() -> None:
    p = argparse.ArgumentParser()
    p.add_argument("--port", required=True)
    p.add_argument("--baud", type=int, default=115200)
    p.add_argument("--out", default="bench.csv")
    args = p.parse_args()

    ser = serial.Serial(args.port, args.baud, timeout=2)
    fh = open(args.out, "a", newline="", encoding="utf-8")
    w = csv.writer(fh)
    if fh.tell() == 0:
        w.writerow(["rx_utc"] + COLS)

    n = 0
    print(f"logging {args.port} -> {args.out}   (Ctrl-C to stop)")
    try:
        while True:
            line = ser.readline().decode("utf-8", "replace").strip()
            if not line or line.startswith("#"):
                continue                       # banner / comment lines
            parts = line.split(",")
            if len(parts) != len(COLS):
                continue                       # partial line, e.g. at startup
            w.writerow([datetime.now(timezone.utc).isoformat(timespec="milliseconds")] + parts)
            fh.flush()
            n += 1
            if n % 10 == 0:
                print(f"{n:>6} rows | Ua={parts[1]} Ub={parts[2]} Uc={parts[3]} "
                      f"| K2U={parts[11]}%")
    except KeyboardInterrupt:
        print(f"\nwrote {n} rows to {args.out}")
    finally:
        fh.close()
        ser.close()


if __name__ == "__main__":
    main()
