#!/bin/bash
# K2U Gen-2 node - flash menu (macOS). Double-click to run.
#   1  Simulation build   synthetic data, every packet "simulated": true. Never field data.
#   2  Final firmware     what you ship: measures, and calibrates ITSELF on the calibration cable
#   3  Offline fallback   offsets from CAL_<date>.csv on the SD card (bench without Wi-Fi)
# Flashing: board on USB-C only, NO mains on the 5-pin plug.
cd "$(dirname "$0")"

find_pio() {
  for p in "$(command -v pio 2>/dev/null)" "$HOME/.platformio/penv/bin/pio" "$HOME/.k2u-pio/bin/pio"; do
    [ -n "$p" ] && [ -x "$p" ] && "$p" --version >/dev/null 2>&1 && { echo "$p"; return 0; }
  done
  return 1
}

PIO=$(find_pio)
if [ -z "$PIO" ]; then
  echo "== Installing PlatformIO (one time, 1-3 min) =="
  rm -rf "$HOME/.k2u-pio"
  for PY in /usr/bin/python3 \
            "$HOME/.anaconda/bin/python3" "$HOME/anaconda3/bin/python3" "$HOME/opt/anaconda3/bin/python3" \
            /opt/homebrew/bin/python3.13 /opt/homebrew/bin/python3.12 /opt/homebrew/bin/python3.11 \
            /usr/local/bin/python3.13 /usr/local/bin/python3.12 /usr/local/bin/python3.11 \
            /Library/Frameworks/Python.framework/Versions/3.1[0-3]/bin/python3; do
    [ -x "$PY" ] || continue
    echo "   trying $PY ($("$PY" --version 2>&1))"
    if "$PY" -m venv "$HOME/.k2u-pio" 2>/dev/null && \
       "$HOME/.k2u-pio/bin/pip" install -q --upgrade pip platformio; then
      PIO="$HOME/.k2u-pio/bin/pio"; break
    fi
    rm -rf "$HOME/.k2u-pio"
  done
  if [ -z "$PIO" ] && command -v brew >/dev/null 2>&1; then
    echo "   trying Homebrew: brew install platformio"
    brew install platformio && PIO=$(command -v pio)
  fi
  if [ -z "$PIO" ]; then
    echo "!! Could not install PlatformIO automatically."
    echo "   Run:  xcode-select --install   (then run this file again)"
    exit 1
  fi
fi
echo "== Using $PIO =="


PYTHON="$(dirname "$PIO")/python"; [ -x "$PYTHON" ] || PYTHON=$(command -v python3)

find_port() {
  PORT=$(ls /dev/cu.wchusbserial* /dev/cu.usbserial* 2>/dev/null | head -1)
  if [ -z "$PORT" ]; then
    echo "!! No CH340 serial port found."
    echo "   Check: board plugged in, USB-C cable is a DATA cable (not charge-only), green LED1 is on."
    exit 1
  fi
  echo "== Board found on $PORT =="
}

flash() {   # $1 = env name ; $2 = slow env name
  echo
  echo "!! Mains OFF on J1. USB-C only. Press Enter to continue, Ctrl+C to stop."; read -r _
  find_port
  if ! "$PIO" run -e "$1" -t upload --upload-port "$PORT"; then
    echo "== Upload at 460800 failed, retrying at 115200 =="
    "$PIO" run -e "$2" -t upload --upload-port "$PORT" || exit 1
  fi
}

calib_id() { sed -n 's/^#define CALIB_ID *"\(.*\)".*/\1/p' src/calibration.h; }

echo
echo "  K2U node - flash menu"
echo
echo "  1) Simulation build   synthetic data, labelled \"simulated\" (never field data)"
echo "  2) Final firmware     the one you ship; calibrates itself on the calibration cable"
echo "  3) Offline fallback   compute offsets from CAL_<date>.csv on the SD card"
echo
read -r -p "  Choose 1-3: " CHOICE

case "$CHOICE" in
1)
  flash node_sim node_sim_slow
  echo "== SIMULATION build flashed. k2u.uz will show this device as SIMULATED while it runs. =="
  "$PIO" device monitor -p "$PORT" -b 115200
  ;;
2)
  flash node node_slow
  cat <<'TXT'

== FINAL firmware flashed. To calibrate this node (once, before shipping): ==
   1. Unplug USB. Close the box.
   2. Plug the CALIBRATION CABLE into a wall socket (through the 30 mA RCD),
      then plug the node's 5-pin plug into the cable.
   3. Within 30 s the screen shows CALIBRATE: 30 min warm-up, then 20 min measuring.
      The k2u.uz device page shows the same progress. Nothing to press.
      Optional: type a multimeter reading of the socket on the device page.
   4. Screen shows CALIBRATED -> unplug. The node keeps its offsets. Ready to ship.
   Live output below (Ctrl+C to stop).
TXT
  "$PIO" device monitor -p "$PORT" -b 115200
  ;;
3)
  echo
  echo "  Drag CAL_<date>.csv from the SD card (folder k2u) into this window, then press Enter:"
  read -r CALFILE
  CALFILE="${CALFILE%"${CALFILE##*[![:space:]]}"}"            # trim trailing spaces
  CALFILE=$(printf '%s' "$CALFILE" | sed "s/\\\\ / /g; s/^'//; s/'$//")
  read -r -p "  Multimeter reading of that socket in volts (Enter to skip): " DMM
  if [ -n "$DMM" ]; then
    "$PYTHON" tools/angle_zero.py "$CALFILE" --dmm "$DMM" || exit 1
  else
    "$PYTHON" tools/angle_zero.py "$CALFILE" || exit 1
  fi
  echo
  echo "  src/calibration.h now holds this node's offsets ($(calib_id))."
  read -r -p "  Flash the final firmware with them now? [y/N] " YN
  if [ "$YN" = "y" ] || [ "$YN" = "Y" ]; then
    flash node node_slow
    echo "== Sending K2U-CALCLEAR so the node drops any older offsets from its flash =="
    "$PYTHON" - "$PORT" <<'PYEOF'
import sys, time, serial
s = serial.Serial(sys.argv[1], 115200, timeout=1)   # opening resets the board
time.sleep(4)
s.write(b"K2U-CALCLEAR\n"); time.sleep(1.5)
print("".join(l for l in s.read_all().decode(errors="replace").splitlines(True) if "CAL" in l) or "(no reply)")
PYEOF
    echo "== Done. Press RESET once (or power-cycle) to load the new offsets. =="
    "$PIO" device monitor -p "$PORT" -b 115200
  fi
  ;;
*)
  echo "Nothing chosen."; exit 0 ;;
esac
