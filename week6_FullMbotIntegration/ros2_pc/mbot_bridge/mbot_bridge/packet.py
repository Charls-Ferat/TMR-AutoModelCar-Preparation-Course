"""
packet.py -- the MBot wire format, in one place. No ROS imports on purpose,
so it can be tested and reused anywhere (same bytes as host_side/mbot_serial.py).

    [SYNC][SPEED][STEER][FLAGS][CRC]       5 bytes

    SYNC  = 0xAA (fixed)
    SPEED = uint8,  0..255
    STEER = int8,  -128..127   (firmware maps about -40..40 to full lock)
    FLAGS = uint8, reserved
    CRC   = XOR of the first 4 bytes
"""

SYNC_BYTE = 0xAA
PACKET_SIZE = 5


def compute_crc(data) -> int:
    crc = 0
    for b in data:
        crc ^= b
    return crc


def build_packet(speed: int, steer: int, flags: int = 0) -> bytes:
    """Clamp the three fields to their byte ranges and return the 5-byte packet."""
    speed = max(0, min(255, int(speed)))
    steer = max(-128, min(127, int(steer))) & 0xFF   # int8 -> two's complement byte
    flags = max(0, min(255, int(flags)))
    body = bytes([SYNC_BYTE, speed, steer, flags])
    return body + bytes([compute_crc(body)])


def steering_to_packet(steering: float, speed: int, steer_scale: float = 40.0) -> bytes:
    """steering in [-1, 1] (e.g. the Week 3/4 model output) -> packet."""
    steering = max(-1.0, min(1.0, float(steering)))
    return build_packet(speed, round(steering * steer_scale))
