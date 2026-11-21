"""
Synthetic three-phase source — MicroPython for the Raspberry Pi Pico.

Generates three 50 Hz sine waves with INDEPENDENTLY SETTABLE amplitude and phase
using PWM plus a simple RC reconstruction filter. Feed the three outputs into the
metering board's voltage inputs and you can command any unbalance you like —
including the ANGULAR case that a variac physically cannot produce — with exactly
known ground truth. Total cost of the rig: about $15.

    Copy to the Pico as main.py, then talk to it over USB serial:

        a 230 225 218        set the three amplitudes in "volts"
        p 0 -118 123         set the three phases in degrees
        f 50                 set frequency
        ?                    print current state and the achieved update rate

WIRING, one per channel (GP0, GP1, GP2):

    GPn ---[ R 3.3k ]---+---[ R 3.3k ]---+---||--- to meter voltage input
                        |                |     C2 (47 uF, AC coupling)
                       === C 10nF       === C 10nF
                        |                |
                       GND              GND

    Two RC stages at fc = 4.8 kHz. Use 1 % resistors and C0G/NP0 capacitors —
    the three channels must MATCH each other; their absolute value matters much
    less. All three channel grounds tie to the meter's COM input.

WHY THE PHASE IS ACCURATE EVEN THOUGH THE TIMING IS NOT
-------------------------------------------------------
Loop jitter in MicroPython shifts all three channels by the same amount at the
same instant, because one pass of the loop writes all three duty registers. The
phase of each channel is baked into its own precomputed table as a float, not
derived from loop timing. So jitter degrades FREQUENCY accuracy slightly and
leaves RELATIVE phase — the only thing K2U depends on — untouched.

MANDATORY FIRST STEP: ZERO THE CHANNELS
---------------------------------------
Command all three channels to identical amplitude and phase:

    a 220 220 220
    p 0 0 0

Then read the meter's UangleA/B/C. They should be identical. Whatever they
actually differ by is the fixed analog offset of your three RC chains and the
board's input stage. Record those three numbers and subtract them from every
later reading. This one step removes component tolerance, filter mismatch and
input-stage differences in a single measurement — which is why 1 % parts are
nice to have rather than essential.
"""

import math
import select
import sys
import time

from machine import PWM, Pin

# ----------------------------------------------------------------- configuration
PINS = (0, 1, 2)          # GP0, GP1, GP2 — one per phase
PWM_FREQ = 122_000        # carrier. 125 MHz / 1024 -> 10-bit resolution
POINTS = 200              # samples per cycle; 200 at 50 Hz = 10 kHz update
FULL_SCALE_V = 260.0      # what "volts" means: this maps to full PWM swing

state = {
    "freq": 50.0,
    "amp": [220.0, 220.0, 220.0],
    "phase": [0.0, -120.0, 120.0],
    "rate": 0.0,
}

pwms = []
for p in PINS:
    w = PWM(Pin(p))
    w.freq(PWM_FREQ)
    pwms.append(w)

tables = [bytearray(), bytearray(), bytearray()]


def rebuild():
    """Precompute one table per channel with its amplitude and phase baked in.

    Phase lives inside sin(), not in a table index, so it is continuous — you
    are not quantised to 360/POINTS degree steps.
    """
    global tables
    new = []
    for ch in range(3):
        a = max(0.0, min(state["amp"][ch], FULL_SCALE_V)) / FULL_SCALE_V
        ph = math.radians(state["phase"][ch])
        # 0.5 offset: PWM is unipolar, so the sine rides on a mid-scale DC level
        # that the 47 uF output capacitor strips off.
        t = [int(32767 * (1.0 + a * math.sin(2 * math.pi * i / POINTS + ph)))
             for i in range(POINTS)]
        new.append(t)
    tables = new


def report():
    print("freq  = {:.2f} Hz".format(state["freq"]))
    print("amp   = {:.1f} {:.1f} {:.1f}  V".format(*state["amp"]))
    print("phase = {:.2f} {:.2f} {:.2f}  deg".format(*state["phase"]))
    print("update rate achieved = {:.0f} Hz  ({:.1f} points/cycle)".format(
        state["rate"], state["rate"] / state["freq"] if state["freq"] else 0))
    # The relative angles are what K2U actually depends on.
    b = state["phase"][1] - state["phase"][0]
    c = state["phase"][2] - state["phase"][0]
    print("relative to A: B {:+.2f} deg, C {:+.2f} deg".format(b, c))


def handle(line):
    parts = line.strip().split()
    if not parts:
        return
    cmd = parts[0].lower()
    try:
        if cmd == "a" and len(parts) == 4:
            state["amp"] = [float(x) for x in parts[1:4]]
            rebuild()
            print("ok amp")
        elif cmd == "p" and len(parts) == 4:
            state["phase"] = [float(x) for x in parts[1:4]]
            rebuild()
            print("ok phase")
        elif cmd == "f" and len(parts) == 2:
            state["freq"] = float(parts[1])
            print("ok freq")
        elif cmd == "?":
            report()
        else:
            print("commands:  a <A> <B> <C>   p <A> <B> <C>   f <Hz>   ?")
    except ValueError:
        print("bad number")


rebuild()

# Non-blocking stdin, so a command never stalls the waveform.
_poller = select.poll()
_poller.register(sys.stdin, select.POLLIN)

print("# synthetic 3-phase source ready — type ? for state")

# --------------------------------------------------------------------- main loop
idx = 0
n = 0
t_mark = time.ticks_us()
target_dt = int(1_000_000 / (state["freq"] * POINTS))

poll = 0
while True:
    t0 = time.ticks_us()

    # One pass writes all three channels, so any jitter is common to all three.
    pwms[0].duty_u16(tables[0][idx])
    pwms[1].duty_u16(tables[1][idx])
    pwms[2].duty_u16(tables[2][idx])

    idx += 1
    if idx >= POINTS:
        idx = 0

    n += 1
    if n >= 2000:                      # measure the real update rate periodically
        now = time.ticks_us()
        el = time.ticks_diff(now, t_mark)
        state["rate"] = n * 1_000_000 / el if el else 0.0
        t_mark = now
        n = 0

    poll += 1
    if poll >= 500:                    # check for a command without stalling output
        poll = 0
        if _poller.poll(0):
            handle(sys.stdin.readline())
        target_dt = int(1_000_000 / (state["freq"] * POINTS))

    # Busy-wait out the remainder of the sample period.
    while time.ticks_diff(time.ticks_us(), t0) < target_dt:
        pass
