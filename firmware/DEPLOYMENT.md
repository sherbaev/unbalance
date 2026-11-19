# One month, unattended, on the 20 kW PV site

The design goal is that you install it, walk away, and come back in thirty days
to a complete dataset. Everything below follows from that.

**The SD card is the record. Wi-Fi is only so you know the box is still alive.**
That is the opposite of the usual IoT arrangement, and it is the right way round
when you get one attempt at a month of data. Three weeks of network outage costs
you nothing.

---

## Do you actually need the SD card?

The firmware runs fine with no card fitted, so this is a real choice.

| | Board alone, Wi-Fi only | Board + SD card (+$15) |
|---|---|---|
| 1 Hz data | On your server, whenever the network is up | Always, on the card |
| 10-minute aggregates | Buffered in the ESP32's own flash and replayed when Wi-Fi returns — **complete either way**, up to ~87 days of backlog | Complete, on the card and in flash |
| A 3-day Wi-Fi outage costs | 3 days of 1 Hz detail. Aggregates survive. | Nothing |
| Router dies while you are away | Same — aggregates survive | Nothing |
| Effort | None. Flash the board, done. | Four wires to a header, plus formatting a card |

**GOST 32144-2013 is assessed on 10-minute values**, so the board alone gives you
a compliance dataset that is complete by construction. What an outage costs you
is the 1 Hz detail — which is what the RUL model's transient features and your
measurement-error figures want.

Straight recommendation: **fit the card.** It is $15 and four wires against the
risk of explaining a hole in your dataset at the defence. But if you want the
simplest possible thing that still produces a defensible month, the board alone
genuinely does that, and you can add the card later without changing any code.

---

## What to order

You already have the IPEM list. These are the parts that turn it from a bench
instrument into something that survives thirty days alone.

| | Part | Qty | ~USD | Why it is on the list |
|---|---|---|---|---|
| **Storage — optional, see the section above** | | | | |
| | microSD module, SPI | 1 | 3 | Shares the SPI bus with the metering IC, CS on GPIO17. Four wires to an existing header. |
| | **High-endurance** microSD 32 GB | 2 | 24 | SanDisk High Endurance or Samsung PRO Endurance — the dashcam/surveillance grade. A normal card doing 2.6 million small writes will fail, and it fails silently. Buy two so one is always in the lab. |
| **Time** | | | | |
| | DS3231SN RTC module + CR2032 | 1 | 4 | Timestamps when Wi-Fi is down. ±2 ppm is ±5 s over the month. Insist on the SN, not the M. |
| **Knowing it is alive** | | | | |
| | OLED SSD1306 0.96″ I²C | 1 | 4 | Shows K₂U, the three voltages, rows written and uptime. One glance from the doorway. Plugs into the IPEM's OLED header. |
| **Surviving power events** | | | | |
| | 5 V UPS module + 2× 18650 | 1 | 16 | The node is powered from the circuit it measures. Without this it dies during exactly the sags and outages worth recording, and a write cut in half is how SD cards corrupt. Feeds the IPEM's micro-USB. |
| | 5 V 2 A USB PSU | 1 | 6 | Charges the UPS, powers everything |
| **Voltage sensing — swap the wall warts for these** | | | | |
| | PCB/DIN 230 V : 12 V AC transformer, 2–3 VA | 3 | 30 | Encapsulated, mounts inside the enclosure, primaries wired to L1/L2/L3 through fuses. Wall-plug adapters are fine on the bench but a permanent install should not depend on three sockets that happen to be on three different phases. |
| **Current** | | | | |
| | YHDC SCT-013-000 (100 A : 50 mA) | 3 | 24 | Clip-on, no wiring risk. At 30 A you sit at a third of range. |
| **Enclosure and protection** | | | | |
| | IP65 enclosure, ≥300×200×120, backplate | 1 | 30 | Holds three transformers, the board, the UPS, and the DIN gear |
| | 4-pole MCB, C-curve, 6 A | 1 | 12 | Isolates all four taps including neutral, so you can open the box without shutting the inverter down |
| | DIN fuse holders + 1 A gG fuses | 3 + 6 | 10 | One per transformer primary |
| | SPD Type 3, 4-pole, Uc 275 V | 1 | 18 | Short-lead device inside the box. If the AC combiner has no Type 2, add one there too. |
| | DIN rail, terminals, glands, wire, ferrules | — | 27 | Divisible glands for the CT leads — the moulded 3.5 mm jack will not pass a standard one |
| | | | **~208** | on top of the IPEM, CTs and cable you already have listed |

Total for the deployable node, everything in: **around $290.**

---

## Before it goes anywhere near the PV board

Three things, in this order. The third one is the one people skip and regret.

**1. Calibrate voltage gain.** One transformer, one phase, compare against your
meter, adjust `UGAIN` in `src/main.cpp` until the reading matches. Repeat per
channel if they differ.

**2. Angle-zero calibration (automatic).** Flash the final firmware
(`flash_sim_mac.command`, option 2). Plug the node into the calibration cable (a wall
plug whose phase feeds L1, L2 *and* L3 of a 5-pin CEE socket, through a 30 mA RCD;
build guide in the project docs). Within 30 s the node sees B and C near 0° instead of
±120°, shows CALIBRATE and sends one raw summary per minute on `k2u/<DEV_ID>/calib`.
After a 30-min warm-up and 20 measuring minutes, k2u.uz computes the offsets
(transformer + divider + filter + chip, per channel), stores a calibration record and
sends them back, retained, on `k2u/<DEV_ID>/cmd`. The node keeps them in flash,
confirms on `k2u/<DEV_ID>/ack`, shows CALIBRATED, and every packet then carries the
`calib_id`. Optional: type a true-RMS multimeter reading of the socket on the device page
during the test to set the absolute voltage scale. No Wi-Fi at the bench: option 3
computes the same offsets from `/k2u/CAL_<date>.csv` on the SD card. Repeat on the cable
after the 30-day campaign to measure the drift (the device page shows it).

This step matters because a **1° error costs 0.58 % of K₂U** against a 2 % limit:
the single largest error term in the whole instrument.

**3. Soak it for 48 hours on your desk.** Full assembly, SD card in, logging.
Then check: are there exactly 172,800 rows? Any gaps? Did the daily file roll
over at midnight? Pull the Wi-Fi and confirm logging continues. Pull the power
and confirm it comes back and resumes. **Do not skip this.** Every failure mode
that will cost you the month shows up in 48 hours on a desk, where fixing it
costs an afternoon instead of a site visit.

---

## Installing it

You said you are qualified, so this is the procedure rather than a lecture — but
the first step is genuinely different from an ordinary board and catches people.

**Shutting down a grid-tied PV system is not the same as opening the main
breaker.** The circuit is back-fed: opening the grid breaker leaves the
inverter's AC terminals live while anti-islanding runs, up to about two seconds,
and the DC link discharges after that. The order is:

1. Shut the inverter down at its own switch
2. Open the **AC** isolator
3. Open the **DC** isolator
4. Wait the time in the inverter manual, typically five minutes
5. Prove dead — and prove your tester on a known live source before and after

Then:

6. **Tap at the main incomer / PCC, not the inverter output**, unless you
   specifically want to characterise the inverter as a source. GOST 32144-2013
   regulates unbalance at the point of common coupling, which is what the thesis
   is about; the inverter then becomes a documented disturbing source in your
   data rather than the thing being measured.
7. PE first, then N, then L1/L2/L3 through the 4-pole MCB and the 1 A fuses to
   the three transformer primaries.
8. Clip the three CTs on the matching phases, arrows consistent. Photograph each
   one in place — the ATM90E32 reports unsigned power and cannot tell you a clamp
   is backwards, so the photograph is your evidence.
9. Antenna outside the enclosure and outside any metal cabinet.
10. Mount in shade. An enclosure in Jizzakh summer sun runs 70 °C+ inside, which
    drifts the very readings you are collecting.

**Before you close the lid:** check the OLED shows sensible voltages, the row
counter is incrementing, `SD OK`, and `wifi OK`. Check the three voltages are not
suspiciously *identical* — on the IPEM that means the single-phase solder link on
the underside is bridged.

---

## The month

| When | What | Why |
|---|---|---|
| Day 1, +1 hour | Check the MQTT status topic, or walk past and read the OLED | Catches the install-day mistakes while the ladder is still out |
| Day 2 | Check row count is about 86,400 per day and `sd_errors` is 0 | The 24-hour mark is when SD and file-rollover problems appear |
| Day 7 | Check again; if you can, pull the card and copy the first week | A week of data in hand means a card failure on day 20 costs you ten days, not thirty |
| Day 30 | Shut down properly, pull the card, copy everything twice | |

The retained MQTT status message carries uptime, rows written, SD state, error
count, RSSI and free heap. Subscribe to `site/+/dev/+/status` and you get the
last one instantly whenever you connect — no need for the node to be online at
that moment.

**The one number to watch is rows per day.** Roughly 86,400 means it is working.
Anything much less means gaps, and gaps are far easier to diagnose on day 2 than
in the analysis.

---

## Getting the results out

```bash
pip install pandas matplotlib
python3 tools/analyse_month.py /Volumes/K2U/k2u --out results/ --csv month.csv
```

It reads every daily file plus the aggregates and prints a **coverage report
before any results**, because a month with a silent three-day hole looks exactly
like a good month until you plot the right thing. It reports the inferred
logging interval, gaps longer than five sample periods, backwards clock steps
from NTP corrections, reboots, and voltages outside a plausible range.

Then the results: K₂U statistics, GOST compliance computed on the **10-minute
aggregates** rather than the 1 Hz samples — the standard is defined on 10-minute
values, and quoting a 1 Hz maximum against a 10-minute limit is the sort of
category error a reviewer enjoys finding — the correlation between PV export and
unbalance, and the diurnal pattern. Five figures land in `results/`.

One thing to carry into the analysis: **`phi2` is blank, not zero, when the
supply is balanced.** The angle of a near-zero phasor is the angle of rounding
noise. Filling those blanks with 0 will drag any average toward a meaningless
value. The script counts them for you.

---

## Data volume

At 1 Hz, one row is about 140 bytes, so a month is roughly **370 MB**. A 32 GB
card holds years. Files roll over daily, so corruption costs one day rather than
the month, and the 10-minute aggregate file is small enough to email.

---

## When something goes wrong

| Symptom | Most likely cause |
|---|---|
| All three voltages identical, K₂U pinned at 0.00 % | The IPEM's single-phase solder link on the underside is bridged |
| Voltages read zero | Transformer primaries not connected, or the tap fuses are blown |
| Metering registers return 0xFFFF after SD writes start | SPI bus contention — drop the SD clock in `initSD()` from 16 MHz to 4 MHz |
| Row count well below 86,400/day | Reboots. Check `events.csv` for BOOT entries and the heap in the status message |
| `sd_errors` climbing | Card wearing out or a bad contact. Swap to the spare card; this is why you bought two |
| K₂U plausible but consistently offset | The angle-zeroing step (step 2 above) was skipped or done wrong |
| Time jumps backwards mid-dataset | An NTP correction. Normal and harmless once, but the analysis script flags it so you can decide |
