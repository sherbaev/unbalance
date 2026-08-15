#!/usr/bin/env python3
"""
Bench data capture: subscribe to the node's MQTT telemetry and append it to a
CSV you can open in pandas or Excel.

    pip install paho-mqtt
    python3 tools/mqtt_to_csv.py --broker 192.168.1.10 --out run01.csv

For Stage 0 bench work you may not have a broker yet — in that case skip MQTT
entirely and capture the serial CSV the firmware also prints:

    python3 tools/serial_to_csv.py --port /dev/ttyUSB0 --out run01.csv

Every row is timestamped on arrival AND carries the device's own sequence
number, so you can detect dropped packets rather than silently interpolating
over them.
"""
import argparse
import csv
import json
import signal
import sys
from datetime import datetime, timezone

try:
    import paho.mqtt.client as mqtt
except ImportError:
    sys.exit("pip install paho-mqtt")

FIELDS = ["rx_utc", "seq", "site_id", "dev_id",
          "u_a", "u_b", "u_c", "ang_a", "ang_b", "ang_c",
          "i_a", "i_b", "i_c", "freq", "u1", "k2u", "k0u", "phi2", "status"]


def main() -> None:
    p = argparse.ArgumentParser()
    p.add_argument("--broker", required=True)
    p.add_argument("--port", type=int, default=1883)
    p.add_argument("--username")
    p.add_argument("--password")
    p.add_argument("--topic", default="site/+/dev/+/telemetry")
    p.add_argument("--out", default="k2u_log.csv")
    args = p.parse_args()

    fh = open(args.out, "a", newline="", encoding="utf-8")
    writer = csv.DictWriter(fh, fieldnames=FIELDS, extrasaction="ignore")
    if fh.tell() == 0:
        writer.writeheader()

    state = {"n": 0, "last_seq": None, "gaps": 0}

    def on_connect(client, _u, _f, rc, *_):
        print(f"connected rc={rc}, subscribing to {args.topic}")
        client.subscribe(args.topic)

    def on_message(_c, _u, msg):
        try:
            d = json.loads(msg.payload.decode())
        except (json.JSONDecodeError, UnicodeDecodeError):
            print(f"  ! unparseable payload on {msg.topic}")
            return
        d["rx_utc"] = datetime.now(timezone.utc).isoformat(timespec="milliseconds")
        writer.writerow(d)
        fh.flush()                      # survive a kill without losing the tail

        seq = d.get("seq")
        if state["last_seq"] is not None and seq is not None and seq != state["last_seq"] + 1:
            state["gaps"] += 1
            print(f"  ! sequence gap: {state['last_seq']} -> {seq}")
        state["last_seq"] = seq
        state["n"] += 1
        if state["n"] % 20 == 0:
            phi = d.get("phi2")
            phi_s = "n/a" if phi is None else f"{phi:7.2f}"
            print(f"{state['n']:>6} rows | Ua={d.get('u_a'):.1f} Ub={d.get('u_b'):.1f} "
                  f"Uc={d.get('u_c'):.1f} | K2U={d.get('k2u'):.3f}% phi2={phi_s} "
                  f"| gaps={state['gaps']}")

    client = mqtt.Client()
    if args.username:
        client.username_pw_set(args.username, args.password)
    client.on_connect = on_connect
    client.on_message = on_message
    client.connect(args.broker, args.port, 60)

    def bye(*_):
        print(f"\nwrote {state['n']} rows to {args.out} ({state['gaps']} sequence gaps)")
        fh.close()
        sys.exit(0)

    signal.signal(signal.SIGINT, bye)
    client.loop_forever()


if __name__ == "__main__":
    main()
