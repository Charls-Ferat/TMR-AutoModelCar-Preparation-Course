// Reads one hex-encoded packet per line from stdin, prints 1 if the ESP32's
// mbotPacketValid() accepts it, else 0. Used by packet_compat.sh.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../esp32_microros_bridge/mbot_packet.h"

int main() {
  char line[256];
  while (fgets(line, sizeof(line), stdin)) {
    std::vector<uint8_t> bytes;
    for (size_t i = 0; line[i] && line[i + 1] && line[i] != '\n'; i += 2) {
      char pair[3] = {line[i], line[i + 1], 0};
      bytes.push_back((uint8_t)strtol(pair, nullptr, 16));
    }
    printf("%d\n", mbotPacketValid(bytes.data(), bytes.size()) ? 1 : 0);
  }
  return 0;
}
