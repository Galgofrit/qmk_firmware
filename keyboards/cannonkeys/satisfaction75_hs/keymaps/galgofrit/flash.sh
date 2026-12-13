#!/bin/sh
# Build, reboot the keyboard into its bootloader over USB, and flash.
# Falls back to the manual way (Fn + Left Ctrl) if the keyboard doesn't answer.
set -e
cd "$(dirname "$0")/../../../../.."

KB=cannonkeys/satisfaction75_hs
KM=galgofrit

qmk compile -kb "$KB" -km "$KM"

# Use the Python that ships with the qmk CLI (it has the hid module).
QMK_PY="$(head -1 "$(command -v qmk)" | sed 's/^#!//')"
"$QMK_PY" - <<'EOF' || echo "Couldn't reach the keyboard. Press Fn + Left Ctrl to continue."
import hid, sys
dev = next((d for d in hid.enumerate(0xCA04, 0x0011) if d["usage_page"] == 0xFF60 and d["usage"] == 0x61), None)
if dev is None:
    sys.exit(1)
h = hid.Device(path=dev["path"])
h.write(bytes([0x00, 0x0B]) + b"BOOT" + bytes(32 - 5))  # report ID 0 + 32-byte packet
h.close()
print("Keyboard is restarting into the bootloader…")
EOF

# The APM32 bootloader often doesn't restart into the new firmware on its own
# (dfu-util's "leave" request times out), so don't fail on that.
qmk flash -kb "$KB" -km "$KM" || true
echo "Flashed. If the keyboard doesn't come back within a few seconds, unplug it and plug it back in."
