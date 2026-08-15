# K₂U node — firmware and tooling

A standalone three-phase voltage-unbalance logger. Install it on the PV board,
walk away, come back in thirty days to a complete dataset.

**→ For the month-long deployment, read [DEPLOYMENT.md](DEPLOYMENT.md).** That
covers the extra parts, the calibration order, the install procedure and the
analysis. This file covers the hardware choice and the traps.

The SD card is the record; Wi-Fi only tells you the box is alive. A three-week
network outage costs nothing.

## What you buy

| | Part | Cost | Note |
|---|---|---|---|
| Metering board | **DitroniX IPEM ESP32 + ATM90E32** (get the `-32UE` variant) | ~$80 | ESP32 and metering IC on one board, 3 voltage inputs, 3 CT jacks. Nothing to solder. |
| *or* | **Elecrow ATM90E32/36 dev kit** + your own ESP32 | ~$38 | Six jumper wires for SPI. Cheaper, 15 minutes of work. |
| Voltage | 3 × **230 V : 9 V AC-AC adapter** (AC output, not DC) | ~$36 | One per phase. Same model, same batch. |
| Current | 3 × **YHDC SCT-013-000** (100 A : 50 mA, no internal burden) | ~$24 | The `-000` suffix matters — you pick the burden. |
| Burden | 3 × **22 Ω 0.1 %** | ~$2 | Only if your board doesn't already fit one. Check the schematic. |

Prefer the **ATM90E36A** over the E32 if the board offers a choice — it adds a
neutral CT input, which is a direct physical check on your computed zero-sequence
component.

## Assembly, in order

1. Plug three CTs into the 3.5 mm jacks.
2. Plug one AC-AC adapter into each voltage input.
3. Plug in USB.

That is the whole hardware build for Stage 1. Everything difficult about this
project is now software and calibration, which is where it should be.

## Getting data out — three levels

**Level 1, 30 minutes, no code.** Flash `esphome/k2u-smoketest.yaml` with
`esphome run`. You get a web page showing all three voltages, currents, powers
and frequency, live. This proves the board, the wiring and the CTs before you
write a line of C++.

**Level 2, the real firmware.** `pio run -t upload`. Reads the voltage phase
angles, computes true symmetrical components, prints CSV on serial and publishes
JSON over MQTT. This is what goes to the field.

**Level 3, capture.** `tools/serial_to_csv.py` needs nothing but a USB cable and
is all you need for the whole Stage 0 validation campaign. `tools/mqtt_to_csv.py`
does the same from the broker once Wi-Fi is in play.

## The trap that would have cost you a month

The ATM90E32 has **two** different phase-angle registers:

| Register | Address | What it is |
|---|---|---|
| `PAngleA/B/C` | 0xF9–0xFB | Angle between **voltage and current** — the power-factor angle |
| `UangleA/B/C` | 0xFD–0xFF | Angle of the **voltage phasor** — what symmetrical components need |

The CircuitSetup Arduino library's `GetPhaseA()` / `GetSignedPhaseAngleA()` and
the ESPHome `phase_angle` sensor both read **PAngle**. Neither exposes `Uangle`.
Build K₂U on `phase_angle` and you get a plausible number that is wrong in a way
no amount of calibration will reveal. `src/main.cpp` reads 0xFD–0xFF directly —
see `atmReadReg()`.

## Verify the math before you trust the hardware

```
python3 tools/verify_k2u.py
```

Re-implements the firmware's `computeUnbalance()` in Python using only real
arithmetic — the same operations in the same order as the C++ — and checks it
against a complex-number reference across seven cases including pure angular
unbalance and a phase loss. Current worst deviation: **2.3e-13**.

It also prints the two numbers that justify this whole design:

- 220 V on all three phases at 0° / −110° / +125° is a true K₂U of **5.17 %**.
  A magnitude-only method reports **0.000 %**.
- A **1°** phase error on one phase costs **0.58 %** of K₂U — against a 2 %
  GOST 32144-2013 limit. This is why the AC-AC adapters must be characterised.

## φ₂ is undefined on a balanced supply

When the negative-sequence phasor is essentially zero its *angle* is the angle of
rounding noise, and it swings across the full circle looking like real signal.
The firmware returns `NAN` and publishes JSON `null` when |U₂| < 0.1 % of |U₁|.
Handle the null downstream rather than plotting it.

## Files

```
DEPLOYMENT.md               the month-long run: parts, calibration, install, checks
platformio.ini              pinned deps; `native` env runs the math tests on your laptop
src/main.cpp                the logger firmware — SD, RTC, watchdog, OLED, MQTT
src/config.example.h        copy to src/config.h and fill in — config.h is gitignored
lib/k2u/k2u.h               the symmetrical-components math, hardware-free
test/test_k2u/              host-side unit tests (pio test -e native)
esphome/k2u-smoketest.yaml  30-minute no-code bring-up, before you write any C++
tools/analyse_month.py      SD card -> coverage report, statistics, five figures
tools/verify_k2u.py         independent check of the math against a complex reference
tools/pico_3phase_source.py synthetic 3-phase source for bench validation
tools/serial_to_csv.py      USB capture — no broker, no Wi-Fi
tools/mqtt_to_csv.py        broker capture, with sequence-gap detection
```

## Calibration order — do not shuffle this

1. Fit the CT lead extensions to **final length** first. Extending a CT lead
   changes its burden and invalidates any calibration done before.
2. Voltage gain per channel against the etalon DMM, logging both **simultaneously**
   (the mains wanders while you sweep).
3. Current gain using the multi-turn loop rig at ~30 A equivalent.
4. Phase-shift characterisation of each AC-AC adapter across the voltage range.
   The differences between the three adapters are your differential phase error.
