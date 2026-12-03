#!/usr/bin/env bash
# Cross-language check: every packet the PC side builds must be accepted by the ESP32's
# C++ validator, every corrupted one rejected, and the two Python encoders must agree.
# Needs: g++ and python3 (no ROS, no Arduino).   Run from anywhere:  bash tests/packet_compat.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
WEEK="$HERE/.."
BIN="$(mktemp -d)/check_packet"

g++ -std=c++11 -Wall -o "$BIN" "$HERE/check_packet.cpp"

python3 - "$WEEK" "$BIN" <<'EOF'
import itertools, subprocess, sys
week, binary = sys.argv[1], sys.argv[2]
sys.path.insert(0, f"{week}/ros2_pc/mbot_bridge")
sys.path.insert(0, f"{week}/host_side")
from mbot_bridge.packet import build_packet, SYNC_BYTE
import mbot_serial

cases = []   # (hex, expected_valid)
for speed, steer, flags in itertools.product([0, 1, 120, 255], [-128, -40, -1, 0, 1, 40, 127], [0, 3, 255]):
    p = build_packet(speed, steer, flags)
    assert p == mbot_serial.build_packet(speed, steer, flags), "PC encoders disagree"
    cases.append((p.hex(), True))
    for i in range(5):                                   # flip one bit in each byte
        bad = bytearray(p); bad[i] ^= 0x10
        cases.append((bytes(bad).hex(), False))
    cases.append((p[:4].hex(), False))                   # truncated
    cases.append((p.hex() + "00", False))                # too long

out = subprocess.run([binary], input="\n".join(h for h, _ in cases) + "\n",
                     capture_output=True, text=True, check=True).stdout.split()
wrong = [(h, e, o) for (h, e), o in zip(cases, out) if int(o) != int(e)]
assert not wrong, f"mismatches: {wrong[:5]}"
print(f"OK: {len(cases)} packets, C++ validator agrees with the Python encoders")
EOF
