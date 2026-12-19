#pragma once

#include <WiFi.h>

namespace ModbusTcp {

inline uint16_t wordAt(const uint8_t* bytes) {
  return (uint16_t(bytes[0]) << 8) | bytes[1];
}

inline bool readExact(WiFiClient& client, uint8_t* dest, size_t length) {
  const uint32_t start = millis();
  size_t used = 0;
  while (used < length && millis() - start < 2000) {
    const int available = client.available();
    if (available > 0) {
      const int count = client.read(dest + used, min(size_t(available), length - used));
      if (count <= 0) return false;
      used += count;
    } else if (!client.connected()) {
      return false;
    } else {
      delay(1);
    }
  }
  return used == length;
}

inline bool readHolding(WiFiClient& client, uint16_t transaction, uint8_t unit,
                        uint16_t address, uint8_t count, uint8_t* data) {
  const uint8_t request[] = {uint8_t(transaction >> 8), uint8_t(transaction), 0, 0, 0, 6, unit, 3,
                             uint8_t(address >> 8), uint8_t(address), 0, count};
  if (client.write(request, sizeof(request)) != sizeof(request)) return false;
  uint8_t header[9];
  if (!readExact(client, header, sizeof(header))) return false;
  const size_t bytes = count * 2;
  if (wordAt(header) != transaction || wordAt(header + 2) != 0 || wordAt(header + 4) != bytes + 3 ||
      header[6] != unit || header[7] != 3 || header[8] != bytes) return false;
  return readExact(client, data, bytes);
}

inline uint32_t doubleWordAt(const uint8_t* bytes) {
  return (uint32_t(wordAt(bytes)) << 16) | wordAt(bytes + 2);
}

inline bool writeHolding(WiFiClient& client, uint8_t unit, uint16_t address,
                         uint8_t count, const uint8_t* data) {
  if (!count || count > 123) return false;
  const uint8_t bytes = count * 2;
  const uint8_t header[] = {0, 1, 0, 0, 0, uint8_t(7 + bytes), unit, 16,
                            uint8_t(address >> 8), uint8_t(address), 0, count, bytes};
  uint8_t request[13 + 246];
  memcpy(request, header, sizeof(header));
  memcpy(request + sizeof(header), data, bytes);
  if (client.write(request, sizeof(header) + bytes) != sizeof(header) + bytes) return false;
  uint8_t reply[12];
  const uint8_t expected[] = {0, 1, 0, 0, 0, 6, unit, 16,
                              uint8_t(address >> 8), uint8_t(address), 0, count};
  return readExact(client, reply, sizeof(reply)) && !memcmp(reply, expected, sizeof(reply));
}

}  // namespace ModbusTcp
