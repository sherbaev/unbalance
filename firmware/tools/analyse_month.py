#!/usr/bin/env python3
"""
Turn a month of SD-card CSV into results.

    pip install pandas matplotlib
    python3 tools/analyse_month.py /Volumes/K2U/k2u --out results/

Point it at the k2u folder from the SD card. It reads every daily file plus the
10-minute aggregates, checks the dataset for the problems that actually occur in
month-long logging runs, and writes the figures and a summary.

WHAT IT CHECKS BEFORE IT PLOTS ANYTHING
  - gaps in the 1 Hz series (reboots, SD dropouts, power cuts)
  - sequence-number discontinuities
  - clock jumps, including NTP corrections going backwards
  - rows where phi2 is blank (balanced supply — undefined, NOT zero)
  - values pinned at limits, which usually means a calibration constant is wrong

A month of data with a silent three-day hole in it looks exactly like a month of
good data until you plot the right thing. That is what the coverage report is for.
"""
import argparse
import sys
from pathlib import Path

try:
    import pandas as pd
except ImportError:
    sys.exit("pip install pandas matplotlib")

GOST_NORMAL, GOST_MAX = 2.0, 4.0


def load(folder: Path) -> tuple:
    daily = sorted(p for p in folder.glob("*.csv")
                   if p.name not in ("agg.csv", "events.csv"))
    if not daily:
        sys.exit(f"no daily CSV files found in {folder}")
    print(f"reading {len(daily)} daily files ...")
    raw = pd.concat((pd.read_csv(p) for p in daily), ignore_index=True)
    raw["ts"] = pd.to_datetime(raw["ts"], errors="coerce")
    raw = raw.dropna(subset=["ts"]).sort_values("ts").reset_index(drop=True)

    agg = pd.DataFrame()
    if (folder / "agg.csv").exists():
        agg = pd.read_csv(folder / "agg.csv")
        agg["window_end"] = pd.to_datetime(agg["window_end"], errors="coerce")
        agg = agg.dropna(subset=["window_end"]).sort_values("window_end")

    # The firmware logs per-phase power; derive the total once, here, so every
    # downstream section can rely on it existing.
    if "p_total" not in raw.columns and {"pa", "pb", "pc"} <= set(raw.columns):
        raw["p_total"] = raw[["pa", "pb", "pc"]].sum(axis=1)

    events = pd.DataFrame()
    if (folder / "events.csv").exists():
        events = pd.read_csv(folder / "events.csv")

    return raw, agg, events


def coverage_report(raw: pd.DataFrame, events: pd.DataFrame) -> dict:
    print("\n" + "=" * 64)
    print("COVERAGE — read this before you believe any of the numbers")
    print("=" * 64)

    dt = raw["ts"].diff().dt.total_seconds()
    # Infer the logging interval rather than assuming 1 Hz — the firmware's rate
    # is configurable, and hard-coding it would report every single row as a gap.
    period = float(dt.median()) if dt.notna().any() else 1.0
    if not period or period <= 0:
        period = 1.0
    threshold = max(5.0, 5.0 * period)

    span = raw["ts"].max() - raw["ts"].min()
    expected = int(span.total_seconds() / period) + 1
    actual = len(raw)
    print(f"first sample     {raw['ts'].min()}")
    print(f"last sample      {raw['ts'].max()}")
    print(f"span             {span.days} days {span.seconds // 3600} h")
    print(f"logging interval {period:g} s  (inferred from the data)")
    print(f"rows present     {actual:,} of {expected:,} expected "
          f"({100 * actual / expected:.2f} %)")

    gaps = raw.loc[dt > threshold, ["ts"]].copy()
    gaps["gap_s"] = dt[dt > threshold].values
    if len(gaps):
        print(f"\ngaps longer than {threshold:g} s: {len(gaps)}  "
              f"(total {gaps['gap_s'].sum() / 3600:.2f} h missing)")
        for _, g in gaps.nlargest(min(10, len(gaps)), "gap_s").iterrows():
            print(f"   {g['ts']}  {g['gap_s'] / 60:9.1f} min")
    else:
        print(f"\nno gaps longer than {threshold:g} s")

    back = (dt < 0).sum()
    if back:
        print(f"\nWARNING: {back} backwards time steps — an NTP correction "
              f"moved the clock. Check events.csv for TIME entries.")

    if "seq" in raw:
        sd = raw["seq"].diff()
        resets = int((sd < 0).sum())
        print(f"\nreboots detected (sequence reset): {resets}")

    if len(events):
        print("\nevent log:")
        print(events["kind"].value_counts().to_string())

    nan_phi = raw["phi2"].isna().sum() if "phi2" in raw else 0
    print(f"\nrows with phi2 blank (balanced, angle undefined): {nan_phi:,} "
          f"({100 * nan_phi / len(raw):.1f} %)")
    print("   Blank means UNDEFINED, not zero. Never fill these with 0 —")
    print("   averaging a zero into phi2 drags the mean toward a meaningless angle.")

    for col, lo, hi in (("ua", 150, 300), ("ub", 150, 300), ("uc", 150, 300)):
        if col in raw:
            out = ((raw[col] < lo) | (raw[col] > hi)).sum()
            if out:
                print(f"\nWARNING: {out:,} rows with {col} outside {lo}-{hi} V — "
                      f"check the calibration constant or the transformer.")

    return {"rows": actual, "expected": expected, "gaps": len(gaps)}


def summarise(raw: pd.DataFrame, agg: pd.DataFrame) -> None:
    print("\n" + "=" * 64)
    print("RESULTS")
    print("=" * 64)

    k = raw["k2u"].dropna()
    print(f"K2U   mean {k.mean():.4f} %   median {k.median():.4f} %   "
          f"p95 {k.quantile(0.95):.4f} %   max {k.max():.4f} %")
    print(f"K0U   mean {raw['k0u'].mean():.4f} %")
    print(f"U1    mean {raw['u1'].mean():.2f} V")

    # GOST 32144-2013 is assessed on 10-minute values, not on 1 Hz samples.
    if len(agg):
        m = agg["k2u_mean"]
        print(f"\nGOST 32144-2013 compliance, on 10-minute means ({len(m):,} windows):")
        print(f"   within 2 % normal limit : {100 * (m <= GOST_NORMAL).mean():6.2f} %")
        print(f"   between 2 % and 4 %     : {100 * ((m > GOST_NORMAL) & (m <= GOST_MAX)).mean():6.2f} %")
        print(f"   above the 4 % maximum   : {100 * (m > GOST_MAX).mean():6.2f} %")
        print("   (the standard uses 10-minute values — quoting 1 Hz maxima "
              "against these limits is a category error a reviewer will catch)")

    if "p_total" in raw and raw["p_total"].abs().sum() > 0:
        print("\nPV EXPORT vs UNBALANCE — the PV-specific result")
        d = raw[["p_total", "k2u"]].dropna()
        d = d[d["p_total"].abs() > 1]
        if len(d) > 100:
            r = d["p_total"].corr(d["k2u"])
            print(f"   correlation of total power with K2U: r = {r:+.4f}  (n = {len(d):,})")
            bins = pd.cut(d["p_total"], 6)
            print("\n   K2U by power band:")
            for b, g in d.groupby(bins, observed=True):
                print(f"      {str(b):<28} n={len(g):>8,}  mean K2U {g['k2u'].mean():.4f} %")

    print("\nDIURNAL PATTERN (mean K2U by hour) — PV sites usually show one:")
    h = raw.groupby(raw["ts"].dt.hour)["k2u"].mean()
    for hour, val in h.items():
        bar = "#" * int(val / max(h.max(), 1e-9) * 44)
        print(f"   {hour:02d}:00  {val:7.4f} %  {bar}")


def plots(raw: pd.DataFrame, agg: pd.DataFrame, out: Path) -> None:
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        print("\n(matplotlib not installed — skipping figures)")
        return

    out.mkdir(parents=True, exist_ok=True)
    src = agg.rename(columns={"window_end": "ts", "k2u_mean": "k2u"}) if len(agg) else raw

    fig, ax = plt.subplots(figsize=(13, 4.5))
    ax.plot(src["ts"], src["k2u"], lw=0.6, color="#3b6ea5")
    ax.axhline(GOST_NORMAL, color="#c9820a", lw=1, ls="--", label="GOST normal 2 %")
    ax.axhline(GOST_MAX, color="#b3453a", lw=1, ls="--", label="GOST maximum 4 %")
    ax.set_ylabel("K₂U (%)"); ax.set_xlabel("")
    ax.set_title("Negative-sequence voltage unbalance over the logging period")
    ax.legend(frameon=False); ax.spines[["top", "right"]].set_visible(False)
    fig.autofmt_xdate(); fig.tight_layout()
    fig.savefig(out / "k2u_timeseries.png", dpi=150); plt.close(fig)

    fig, ax = plt.subplots(figsize=(7, 4.5))
    ax.hist(raw["k2u"].dropna(), bins=140, color="#3b6ea5")
    ax.axvline(GOST_NORMAL, color="#c9820a", lw=1, ls="--")
    ax.axvline(GOST_MAX, color="#b3453a", lw=1, ls="--")
    ax.set_xlabel("K₂U (%)"); ax.set_ylabel("samples")
    ax.set_title("Distribution of K₂U")
    ax.spines[["top", "right"]].set_visible(False)
    fig.tight_layout(); fig.savefig(out / "k2u_histogram.png", dpi=150); plt.close(fig)

    fig, ax = plt.subplots(figsize=(7, 4.5))
    h = raw.groupby(raw["ts"].dt.hour)["k2u"].agg(["mean", "std"])
    ax.plot(h.index, h["mean"], color="#3b6ea5", marker="o", ms=3)
    ax.fill_between(h.index, h["mean"] - h["std"], h["mean"] + h["std"],
                    alpha=0.18, color="#3b6ea5")
    ax.set_xlabel("hour of day"); ax.set_ylabel("K₂U (%)")
    ax.set_title("Diurnal pattern (mean ± 1σ)")
    ax.spines[["top", "right"]].set_visible(False)
    fig.tight_layout(); fig.savefig(out / "k2u_diurnal.png", dpi=150); plt.close(fig)

    if "p_total" in raw:
        d = raw[["p_total", "k2u"]].dropna()
        d = d[d["p_total"].abs() > 1]
        if len(d) > 100:
            fig, ax = plt.subplots(figsize=(7, 4.5))
            ax.scatter(d["p_total"], d["k2u"], s=1.2, alpha=0.10, color="#3b6ea5",
                       edgecolors="none")
            ax.set_xlabel("total active power (W)"); ax.set_ylabel("K₂U (%)")
            ax.set_title("Unbalance versus PV export")
            ax.spines[["top", "right"]].set_visible(False)
            fig.tight_layout(); fig.savefig(out / "k2u_vs_power.png", dpi=150); plt.close(fig)

    fig, ax = plt.subplots(figsize=(13, 4))
    for c, lbl in (("ua", "U$_A$"), ("ub", "U$_B$"), ("uc", "U$_C$")):
        if c in src:
            ax.plot(src["ts"], src[c], lw=0.6, label=lbl)
    ax.set_ylabel("phase voltage (V)")
    ax.set_title("Phase-to-neutral voltages")
    ax.legend(frameon=False); ax.spines[["top", "right"]].set_visible(False)
    fig.autofmt_xdate(); fig.tight_layout()
    fig.savefig(out / "phase_voltages.png", dpi=150); plt.close(fig)

    print(f"\nfigures written to {out}/")


def main() -> None:
    p = argparse.ArgumentParser()
    p.add_argument("folder", help="the k2u folder from the SD card")
    p.add_argument("--out", default="results", help="where to write figures")
    p.add_argument("--csv", help="also write the merged dataset here")
    a = p.parse_args()

    raw, agg, events = load(Path(a.folder))
    coverage_report(raw, events)
    summarise(raw, agg)
    plots(raw, agg, Path(a.out))

    if a.csv:
        raw.to_csv(a.csv, index=False)
        print(f"merged dataset written to {a.csv}  ({len(raw):,} rows)")


if __name__ == "__main__":
    main()
