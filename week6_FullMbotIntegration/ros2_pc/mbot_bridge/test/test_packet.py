"""Pure-Python tests for the packet format. Run:  python3 test_packet.py  (or pytest)."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from mbot_bridge.packet import PACKET_SIZE, SYNC_BYTE, build_packet, compute_crc, steering_to_packet


def decode_like_firmware(p: bytes):
    """What the MBot's receivePacket() does with 5 bytes."""
    assert len(p) == PACKET_SIZE and p[0] == SYNC_BYTE
    assert p[4] == compute_crc(p[:4])
    return p[1], (p[2] - 256 if p[2] >= 128 else p[2]), p[3]


def test_roundtrip_and_clamping():
    assert decode_like_firmware(build_packet(120, 20)) == (120, 20, 0)
    assert decode_like_firmware(build_packet(150, -40, 3)) == (150, -40, 3)
    assert decode_like_firmware(build_packet(999, 999, 999)) == (255, 127, 255)
    assert decode_like_firmware(build_packet(-5, -999, -1)) == (0, -128, 0)


def test_steering_mapping():
    assert decode_like_firmware(steering_to_packet(0.5, 120)) == (120, 20, 0)
    assert decode_like_firmware(steering_to_packet(-1.0, 120)) == (120, -40, 0)
    assert decode_like_firmware(steering_to_packet(7.0, 120)) == (120, 40, 0)   # clamped to [-1, 1]


def test_known_bytes():
    assert list(build_packet(120, 20)) == [170, 120, 20, 0, 198]


if __name__ == "__main__":
    for name, fn in list(globals().items()):
        if name.startswith("test_"):
            fn()
            print("ok", name)
