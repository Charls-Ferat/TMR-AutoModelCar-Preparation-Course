// mbot_packet.h -- the MBot wire format check, kept free of Arduino/ROS includes
// so it can also be compiled and tested on a PC (see ../tests/).
//
//   [SYNC][SPEED][STEER][FLAGS][CRC]     CRC = XOR of the first 4 bytes
#pragma once
#include <stddef.h>
#include <stdint.h>

#define MBOT_SYNC_BYTE   0xAA
#define MBOT_PACKET_SIZE 5

static inline uint8_t mbotCrc(const uint8_t *data, size_t length) {
  uint8_t crc = 0;
  for (size_t i = 0; i < length; i++) {
    crc ^= data[i];
  }
  return crc;
}

// True only for exactly 5 bytes, starting with SYNC, with a matching CRC.
static inline bool mbotPacketValid(const uint8_t *data, size_t length) {
  return data != NULL
      && length == MBOT_PACKET_SIZE
      && data[0] == MBOT_SYNC_BYTE
      && data[MBOT_PACKET_SIZE - 1] == mbotCrc(data, MBOT_PACKET_SIZE - 1);
}
