#!/usr/bin/env python3
"""Copy a .jsonl file into the K2U node's SD-card outbox over USB (card stays in the board).
usage: upload_outbox.py FILE.jsonl [PORT]   (needs pyserial; PlatformIO's Python has it)"""
import glob, os, sys, time
import serial

path = sys.argv[1]
port = sys.argv[2] if len(sys.argv) > 2 else (sorted(glob.glob("/dev/cu.wchusbserial*") + glob.glob("/dev/cu.usbserial*")) or [None])[0]
if not port:
    sys.exit("!! board not found on USB (close any serial monitor and check the cable)")
name = os.path.basename(path)
lines = [l.rstrip("\n") for l in open(path) if l.strip()]
print(f"== {len(lines)} lines of {name} -> {port}")

s = serial.Serial()
s.port, s.baudrate, s.timeout = port, 115200, 1
s.dtr = False; s.rts = False                    # do not reset the board when opening
s.open()

def wait_for(prefixes, seconds):
    end = time.time() + seconds
    while time.time() < end:
        l = s.readline().decode(errors="replace").strip()
        for p in prefixes:
            if l.startswith(p):
                return l
    return None

ready = None
for attempt in range(8):                        # the board may be busy booting / connecting
    s.reset_input_buffer()
    s.write(f"K2U-UPLOAD {name} {len(lines)}\n".encode())
    ready = wait_for(["K2U-READY", "K2U-ABORT"], 6)
    if ready: break
    print("   waiting for the board ...")
if not ready or ready.startswith("K2U-ABORT"):
    sys.exit(f"!! board did not accept the upload: {ready}  (flash the latest firmware first)")

t0, sent = time.time(), 0
for i in range(0, len(lines), 20):
    chunk = lines[i:i + 20]
    s.write(("\n".join(chunk) + "\n").encode())
    sent += len(chunk)
    ack = wait_for(["K2U-ACK", "K2U-ABORT"], 20)
    if not ack or ack.startswith("K2U-ABORT"):
        sys.exit(f"!! upload stopped at line {sent}: {ack}")
    if sent % 1000 < 20 or sent == len(lines):
        rate = sent / max(time.time() - t0, 0.1)
        print(f"   {sent}/{len(lines)} lines  ({rate:.0f} lines/s, ~{(len(lines)-sent)/max(rate,1)/60:.1f} min left)")
done = wait_for(["K2U-DONE", "K2U-ABORT"], 30)
print("==", done)
s.close()
sys.exit(0 if done and "queued" in done else 1)
