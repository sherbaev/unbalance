#!/usr/bin/env python3
"""Angle-zero calibration of the K2U Gen-2 node -> src/calibration.h

Input: the CAL_<date>.csv written by the node_cal build while ONE phase feeds L1, L2
and L3 of J1. Every channel then sees the same voltage, so the true angle between
them is 0 deg and the true magnitudes are equal. Whatever the node reports is its own
error: transformer + 39k/1k divider + 1k/33 nF filter + chip, per channel.

  ANGLE_OFFSET[b,c] = median raw angle of B and C relative to A   (deg)
  U_TRIM[b,c]       = median(Ua) / median(Ub or Uc)               (gain match to A)
  UGAIN (optional)  = UGAIN_old * V_dmm / median(Ua)              (absolute scale)

  python3 tools/angle_zero.py /Volumes/SD/k2u/CAL_2026-11-20.csv [--dmm 229.4]
  python3 tools/angle_zero.py /dev/cu.wchusbserial110 --minutes 20      (live serial)
"""
import argparse, cmath, csv, datetime as dt, math, os, re, shutil, statistics, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
CAL_H = os.path.normpath(os.path.join(HERE, "..", "src", "calibration.h"))
COLS = "ts_utc,seq,ua,ub,uc,ang_a,ang_b,ang_c,freq,u1,k2u,k0u,phi2,status,time_ok".split(",")
U_MIN = 115.0                 # half of nominal: below = no mains on that input


def norm180(d):
    d = math.fmod(d, 360.0)
    return d - 360.0 if d > 180.0 else (d + 360.0 if d <= -180.0 else d)


def parse_line(line):
    p = line.strip().split(",")
    if len(p) != len(COLS) or not p[0][:2] == "20":
        return None
    r = dict(zip(COLS, p))
    try:
        t = dt.datetime.strptime(r["ts_utc"], "%Y-%m-%dT%H:%M:%SZ")
        return dict(t=t, ua=float(r["ua"]), ub=float(r["ub"]), uc=float(r["uc"]),
                    aa=float(r["ang_a"]), ab=float(r["ang_b"]), ac=float(r["ang_c"]))
    except ValueError:
        return None


def read_file(path):
    with open(path, newline="") as f:
        return [r for r in (parse_line(l) for l in f) if r]


def read_serial(port, minutes):
    import serial                                  # pyserial ships with PlatformIO
    rows, end = [], time.time() + minutes * 60
    with serial.Serial(port, 115200, timeout=2) as s:
        print(f"Reading {port} for {minutes} min ...")
        while time.time() < end:
            l = s.readline().decode(errors="replace")
            if l.startswith("# CAL"):
                print(" ", l.strip())
            r = parse_line(l)
            if r:
                rows.append(r)
    return rows


def k2u_pct(ua, ub, uc, ab, ac):
    a = cmath.exp(2j * math.pi / 3)
    A, B, C = ua, cmath.rect(ub, math.radians(ab)), cmath.rect(uc, math.radians(ac))
    return 100 * abs((A + a * a * B + a * C) / 3) / abs((A + a * B + a * a * C) / 3)


def iqr(v):
    q = statistics.quantiles(v, n=4)
    return q[2] - q[0]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("source", help="CAL_<date>.csv from the SD card, or a serial port /dev/cu.*")
    ap.add_argument("--skip-min", type=float, default=30, help="warm-up minutes to drop (default 30)")
    ap.add_argument("--minutes", type=float, default=20, help="serial only: how long to record")
    ap.add_argument("--dmm", type=float, help="true-RMS multimeter reading of the phase during the test, V")
    ap.add_argument("--dry-run", action="store_true", help="print, do not write calibration.h")
    a = ap.parse_args()

    src = a.source.strip().strip("'\"").replace("\\ ", " ")
    rows = read_serial(src, a.minutes) if src.startswith("/dev/") else read_file(src)
    if not rows:
        sys.exit("!! No data rows found. Is this a CAL_*.csv written by the node_cal build?")
    t0 = rows[0]["t"]
    skip = 0 if src.startswith("/dev/") else a.skip_min
    use = [r for r in rows if (r["t"] - t0).total_seconds() >= skip * 60
           and min(r["ua"], r["ub"], r["uc"]) > U_MIN]
    span = len(use) / 60.0
    print(f"Rows: {len(rows)} total, {len(use)} used after {skip:g} min warm-up and the mains check "
          f"({span:.1f} min of 1-s samples)")
    if span < 10:
        sys.exit("!! Need at least 10 minutes of samples with mains on all three inputs after the warm-up.\n"
                 "   Log longer, or use --skip-min 0 if the node was already warm.")

    b = [norm180(r["ab"] - r["aa"]) for r in use]
    c = [norm180(r["ac"] - r["aa"]) for r in use]
    ua, ub, uc = (statistics.median(r[k] for r in use) for k in ("ua", "ub", "uc"))
    ob, oc = statistics.median(b), statistics.median(c)

    # ---- sanity checks: the whole point is that all three inputs see the SAME phase
    if abs(ob) > 10 or abs(oc) > 10:
        hint = (" They look like ~120 deg apart: the node is still on three phases."
                if abs(abs(ob) - 120) < 15 or abs(abs(oc) - 120) < 15 else "")
        sys.exit(f"!! B = {ob:+.2f} deg, C = {oc:+.2f} deg relative to A: NOT the same phase on all "
                 f"three inputs.{hint}\n   Calibration NOT written.")
    warn = []
    if iqr(b) > 0.3 or iqr(c) > 0.3:
        warn.append(f"angle spread is large (IQR B {iqr(b):.2f}, C {iqr(c):.2f} deg): noisy supply or loose wiring")
    tb, tc = ua / ub, ua / uc
    if abs(tb - 1) > 0.02 or abs(tc - 1) > 0.02:
        warn.append(f"channel gains differ by more than 2 % (B x{tb:.4f}, C x{tc:.4f}): check the 0.1 % dividers")

    old = open(CAL_H).read() if os.path.exists(CAL_H) else ""
    m = re.search(r"UGAIN\s*=\s*(\d+)", old)
    ugain_old = int(m.group(1)) if m else 36650
    ugain = ugain_old
    if a.dmm:
        ugain = round(ugain_old * a.dmm / ua)
        if not 1000 <= ugain <= 65535:
            sys.exit(f"!! UGAIN would be {ugain} (outside 1000..65535): check the --dmm value.")

    bias = k2u_pct(230, 230, 230, -120 + ob, 120 + oc)    # what a perfect grid would have read as
    day = use[0]["t"].strftime("%Y%m%d")
    cal_id = f"AZ-{day}" + ("-UG" if a.dmm else "")
    note = (f"{len(use)} s same-phase test, IQR B {iqr(b):.3f} C {iqr(c):.3f} deg, "
            f"Ua {ua:.2f} Ub {ub:.2f} Uc {uc:.2f} V" + (f", DMM {a.dmm:.2f} V" if a.dmm else ""))

    print(f"""
  Raw angle of B vs A  (median) : {ob:+.3f} deg   -> ANGLE_OFFSET[1]
  Raw angle of C vs A  (median) : {oc:+.3f} deg   -> ANGLE_OFFSET[2]
  Magnitudes Ua / Ub / Uc       : {ua:.2f} / {ub:.2f} / {uc:.2f} V
  U_TRIM (gain match to A)      : 1.00000 / {tb:.5f} / {tc:.5f}
  UGAIN                         : {ugain_old} -> {ugain}{'' if a.dmm else '  (unchanged: no --dmm reading)'}
  K2U bias these offsets caused : {bias:.2f} %  on a perfectly balanced grid (now removed)
  CALIB_ID                      : {cal_id}""")
    for w in warn:
        print("  WARNING:", w)

    text = f"""// =============================================================================
//  K2U node CALIBRATION CONSTANTS - one file per physical board.
//  Written by tools/angle_zero.py on {dt.datetime.now(dt.timezone.utc):%Y-%m-%d %H:%M} UTC from
//  {os.path.basename(src)}. Previous version: calibration.h.bak-<time>.
//  Procedure: DEPLOYMENT.md, "Angle-zero calibration".
// =============================================================================
#pragma once

#define CALIB_ID   "{cal_id}"
#define CALIB_DATE "{use[0]['t']:%Y-%m-%d}"
#define CALIB_NOTE "{note}"

// ATM90E32 voltage-gain register (one value for all three channels).
static const unsigned short UGAIN = {ugain};{'' if a.dmm else '   // NOT checked against a multimeter yet'}

// Channel-to-channel magnitude trim relative to channel A (same-phase test).
static const float U_TRIM[3] = {{1.00000f, {tb:.5f}f, {tc:.5f}f}};

// Per-channel voltage-angle offsets (deg) from the same-phase test.
// Reported angle = raw Uangle - ANGLE_OFFSET[phase]. A is the reference (always 0).
static const float ANGLE_OFFSET[3] = {{0.000f, {ob:.3f}f, {oc:.3f}f}};
"""
    if a.dry_run:
        print("\n--dry-run: calibration.h not written. It would be:\n\n" + text)
        return
    if old:
        bak = f"{CAL_H}.bak-{dt.datetime.now():%Y%m%d-%H%M%S}"
        shutil.copy2(CAL_H, bak)
        print(f"\n  Old file kept as {os.path.basename(bak)}")
    open(CAL_H, "w").write(text)
    print(f"  Written: {CAL_H}\n  Next: normal 3-phase wiring, then flash the measurement build.")


if __name__ == "__main__":
    main()
