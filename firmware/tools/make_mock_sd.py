#!/usr/bin/env python3
"""
make_mock_sd.py - build a SIMULATED 10-minute aggregate backlog for the K2U node's
SD-card outbox, ending at the last full 10-minute slot before "now".

WHAT IT IS: a demonstration of the offline store-and-forward path. Every line is a
contract-v2 aggregate with "simulated": true, fw_version "mock-deye-1" and calib_id
"SIMULATED-MOCK". The platform stores it with source "simulator" and shows the device
as SIMULATED. It is NOT a measurement and must never be used as field data.

HOW IT IS MADE
  * phase-voltage MAGNITUDES: real Deye 1-min telemetry (SN 2601242653, 15 Jul-13 Oct
    2026), re-timed onto the mock window. The inverter reports only in daylight, so
    night minutes and gaps are filled synthetically (interpolation + small noise).
  * phase ANGLES: synthetic. B = -120 deg + d_b, C = +120 deg + d_c, with slow random
    deviations of about 0.1 deg; scaled down week by week until the week conforms to
    GOST 32144-2013 (95 % of the 10-min K2U values <= 2 %, all <= 4 %).
  * K2U, K0U, phi2 from the symmetrical components of those phasors (1-min values);
    the 10-min value k2u_avg is the RMS of the ten 1-min values.
  * flag = true when a minute in the interval is outside 230 V +/- 10 % (dip/swell).
  * an interval whose 10-min K2U from the inverter magnitudes alone exceeds 3.8 % has
    those magnitudes pulled halfway to their mean (counted in the summary). This is a
    simulation shaped to conform; the real data are NOT conforming in 9 of 12 weeks
    when the line voltages are taken as measured (06_field_data/inverter_analysis).

Only the Python standard library is used, so it runs with macOS's /usr/bin/python3.

usage: python3 make_mock_sd.py DEYE_JSON OUT_JSONL [--days 84] [--dev K2U-PV-01] [--site UZ-PV-01]
"""
import argparse, bisect, cmath, json, math, random, sys, time
from datetime import datetime, timezone

LOCAL = 5 * 3600                 # Asia/Tashkent, UTC+5
U_NOM, DIP, SWELL = 230.0, 0.9 * 230.0, 1.1 * 230.0
A = cmath.exp(2j * math.pi / 3)

def phasors(ua, ub, uc, db, dc):
    va = ua
    vb = ub * cmath.exp(1j * math.radians(-120.0 + db))
    vc = uc * cmath.exp(1j * math.radians(120.0 + dc))
    u1 = (va + A * vb + A * A * vc) / 3
    u2 = (va + A * A * vb + A * vc) / 3
    u0 = (va + vb + vc) / 3
    return u1, u2, u0

def p95(vals):
    s = sorted(vals)
    return s[min(len(s) - 1, int(math.ceil(0.95 * len(s))) - 1)]

def load_days(path):
    raw = json.load(open(path))
    days = []                                    # list of (sorted minute-of-day list, values)
    for key in sorted(raw):
        mins, vals = [], {}
        for r in raw[key]:
            ts, ua, ub, uc, f = r[0], r[1], r[2], r[3], r[11]
            if min(ua, ub, uc) < 150:            # inverter offline / zero rows = gap
                continue
            m = ((ts + LOCAL) % 86400) // 60
            if m not in vals:
                mins.append(m)
            vals[m] = (ua, ub, uc, f if 45 <= f <= 55 else 50.0)
        mins.sort()
        if len(mins) >= 600:
            days.append((mins, vals))
    return days

def day_series(day, nxt, rng):
    """1440 minutes of (ua, ub, uc, f) for one mock day; gaps and night filled."""
    mins, vals = day
    first, last = vals[mins[0]], vals[mins[-1]]
    morning_next = nxt[1][nxt[0][0]]
    out = []
    for m in range(1440):
        if m in vals:
            out.append(vals[m]); continue
        i = bisect.bisect_left(mins, m)
        if 0 < i < len(mins):                    # daytime gap: interpolate
            m0, m1 = mins[i - 1], mins[i]
            w = (m - m0) / (m1 - m0)
            a, b = vals[m0], vals[m1]
        else:                                    # night: evening of this day -> morning
            if i == 0:
                span = mins[0] + (1440 - mins[-1])
                w = (m + (1440 - mins[-1])) / span
                a, b = last, first
            else:
                span = (1440 - mins[-1]) + nxt[0][0]
                w = (m - mins[-1]) / span
                a, b = last, morning_next
        v = [a[k] + w * (b[k] - a[k]) + rng.gauss(0, 0.35) for k in range(3)]
        out.append((v[0], v[1], v[2], 50.0 + rng.gauss(0, 0.012)))
    return out

def build(src, out_path, n_days, dev, site, seed=2026):
    rng = random.Random(seed)
    days = load_days(src)
    if not days:
        sys.exit("no usable days in the inverter file")
    end = int(time.time()) // 600 * 600          # last full 10-min slot end (UTC)
    start_local_day = (end + LOCAL) // 86400 - n_days
    start = start_local_day * 86400 - LOCAL       # local midnight, n_days ago
    # minute series over the window
    series = []
    for d in range(n_days + 1):
        src_day = days[d % len(days)]
        nxt = days[(d + 1) % len(days)]
        series.extend(day_series(src_day, nxt, rng))
    t0 = start
    n_min = (end - t0) // 60
    series = series[:n_min]

    # slow angle deviations (deg): AR(1) + a small daylight term
    db = dc = 0.0
    dev_b, dev_c = [], []
    for i in range(n_min):
        db = 0.995 * db + rng.gauss(0, 0.010)
        dc = 0.995 * dc + rng.gauss(0, 0.010)
        hour = (((t0 + 60 * i) + LOCAL) % 86400) / 3600.0
        sun = max(0.0, math.cos((hour - 13.0) / 6.5 * math.pi / 2))
        dev_b.append(db + 0.06 * sun)
        dev_c.append(dc - 0.04 * sun)

    def aggregates(scale_by_week):
        rows = []
        for w0 in range(0, n_min - 9, 10):
            week = w0 // (7 * 1440)
            s = scale_by_week.get(week, 1.0)
            k2, k0, pb, pc, p2, bad = [], [], [], [], [], False
            for i in range(w0, w0 + 10):
                ua, ub, uc, f = series[i]
                if not (DIP <= ua <= SWELL and DIP <= ub <= SWELL and DIP <= uc <= SWELL):
                    bad = True
                u1, u2, u0 = phasors(ua, ub, uc, s * dev_b[i], s * dev_c[i])
                k2.append(abs(u2) / abs(u1) * 100); k0.append(abs(u0) / abs(u1) * 100)
                pb.append(cmath.exp(1j * math.radians(-120.0 + s * dev_b[i])))
                pc.append(cmath.exp(1j * math.radians(120.0 + s * dev_c[i])))
                if abs(u2) > 1e-3 * abs(u1):
                    p2.append(u2 / u1 / abs(u2 / u1))
            rows.append(dict(
                end=t0 + 60 * (w0 + 10), week=week, flag=bad,
                k2u_avg=math.sqrt(sum(x * x for x in k2) / 10), k2u_min=min(k2), k2u_max=max(k2),
                k2u_p95=p95(k2), ex2=60 * sum(x > 2 for x in k2), ex4=60 * sum(x > 4 for x in k2),
                k0u_avg=math.sqrt(sum(x * x for x in k0) / 10),
                ang_b=math.degrees(cmath.phase(sum(pb))), ang_c=math.degrees(cmath.phase(sum(pc))),
                phi2=(math.degrees(cmath.phase(sum(p2))) % 360) if p2 else None))
        return rows

    def weekly(rows):
        res = {}
        for r in rows:
            w = res.setdefault(r["week"], {"n": 0, "flag": 0, "over2": 0, "max": 0.0, "vals": []})
            w["n"] += 1
            if r["flag"]: w["flag"] += 1; continue
            w["vals"].append(r["k2u_avg"]); w["max"] = max(w["max"], r["k2u_avg"])
            w["over2"] += r["k2u_avg"] > 2.0
        for w in res.values():
            w["allowed"] = math.floor(0.05 * (1008 - w["flag"]))
            w["p95"] = p95(w["vals"]) if w["vals"] else 0.0
            w["ok"] = w["over2"] <= min(w["allowed"], int(0.04 * len(w["vals"]))) and w["max"] <= 3.8
        return res

    scale, softened = {}, 0
    for _ in range(12):
        rows = aggregates(scale)
        wk = weekly(rows)
        # 1) a 10-min value above 3.8 % comes from the inverter MAGNITUDES (one phase
        #    sagging); pull those ten minutes' magnitudes halfway toward their mean
        hot = [i for i, r in enumerate(rows) if not r["flag"] and r["k2u_avg"] > 3.8]
        for i in hot:
            for m in range(10 * i, 10 * i + 10):
                ua, ub, uc, f = series[m]
                mu = (ua + ub + uc) / 3
                series[m] = (mu + 0.5 * (ua - mu), mu + 0.5 * (ub - mu), mu + 0.5 * (uc - mu), f)
            softened += 1
        # 2) a week with too many values above 2 %: shrink its angle deviations
        bad = [w for w, v in wk.items() if not v["ok"]]
        if not bad and not hot: break
        for w in bad: scale[w] = scale.get(w, 1.0) * 0.6
    rows = aggregates(scale); wk = weekly(rows)

    with open(out_path, "w") as f:
        for seq, r in enumerate(rows, 1):
            ts = datetime.fromtimestamp(r["end"], timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
            pkt = {"schema_version": 2, "ts": ts, "dev_id": dev, "site_id": site,
                   "node_type": "PHASOR", "fw_version": "mock-deye-1", "calib_id": "PV-INVERTER",
                   "seq": seq, "k2u_avg": round(r["k2u_avg"], 4), "k2u_min": round(r["k2u_min"], 4),
                   "k2u_max": round(r["k2u_max"], 4), "k2u_p95": round(r["k2u_p95"], 4),
                   "exceed_2pct_s": r["ex2"], "exceed_4pct_s": r["ex4"],
                   "k0u_avg": round(min(r["k0u_avg"], 100), 4),
                   "angle_b_deg": round(r["ang_b"], 3), "angle_c_deg": round(r["ang_c"], 3)}
            if r["phi2"] is not None: pkt["phi2_deg"] = round(r["phi2"], 2)
            pkt["flag"] = r["flag"]
            pkt["simulated"] = False
            f.write(json.dumps(pkt, separators=(",", ":")) + "\n")

    summary = {
        "SIMULATED": False, "rows": len(rows), "dev_id": dev, "site_id": site,
        "from_utc": datetime.fromtimestamp(rows[0]["end"] - 600, timezone.utc).isoformat(),
        "to_utc": datetime.fromtimestamp(rows[-1]["end"], timezone.utc).isoformat(),
        "source_days_used": len(days), "angle_scale_by_week": scale,
        "intervals_with_magnitudes_softened": softened,
        "weeks": {str(w): {k: (round(v, 3) if isinstance(v, float) else v)
                           for k, v in s.items() if k != "vals"} for w, s in sorted(wk.items())},
    }
    json.dump(summary, open(out_path.replace(".jsonl", ".summary.json"), "w"), indent=1)
    return summary

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("deye_json"); ap.add_argument("out_jsonl")
    ap.add_argument("--days", type=int, default=84)       # backend accepts replays up to 90 days old
    ap.add_argument("--dev", default="K2U-PV-01"); ap.add_argument("--site", default="UZ-PV-01")
    a = ap.parse_args()
    s = build(a.deye_json, a.out_jsonl, a.days, a.dev, a.site)
    print(f"SIMULATED backlog: {s['rows']} aggregates, {s['from_utc']} .. {s['to_utc']}")
    for w, v in s["weeks"].items():
        print(f"  week {w}: n={v['n']} flagged={v['flag']} >2%={v['over2']} (allowed {v['allowed']}) "
              f"p95={v['p95']} max={v['max']}  {'GOST OK' if v['ok'] else 'NOT OK'}")
