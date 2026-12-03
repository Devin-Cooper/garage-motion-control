#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "remote_config.h"

// Builds the light-remote packet and its on-air frame body. The values that identify one remote
// and its lights are in remote_config.h.
namespace RemoteFrame {

constexpr size_t PacketBytes = 13;
constexpr size_t BodyBytes = 204;

enum Command : uint8_t {
  Nightlight = 0x90,
  Cycle = 0x92,
  Confirm = 0x95,
  TemperatureDown = 0xA3,
  TemperatureUp = 0xA4,
  BrightnessUp = 0xA6,
  BrightnessDown = 0xA7,
  On = 0xAA,
  Off = 0xAB
};

// CRC-16/KERMIT (polynomial 0x1021, reflected form 0x8408, initial value 0, no final XOR).
inline uint16_t crc16Kermit(const uint8_t *data, size_t size) {
  uint16_t crc = 0;
  for (size_t i = 0; i < size; i++) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; bit++) crc = (crc & 1) ? (crc >> 1) ^ 0x8408 : crc >> 1;
  }
  return crc;
}

inline void packet(uint8_t command, uint8_t group, uint8_t counter, uint8_t out[PacketBytes]) {
  out[0] = 0x80;
  out[1] = 0x03;
  out[2] = 0x80;
  out[3] = 0x03;
  out[4] = 0x06;
  out[5] = static_cast<uint8_t>(0x30 + group);
  out[6] = RemoteConfig::PacketByte6;
  out[7] = command;
  out[8] = counter;
  out[9] = static_cast<uint8_t>(out[5] + out[6] + out[7] + out[8]);
  out[10] = RemoteConfig::PacketByte10;
  const uint16_t crc = crc16Kermit(out + 4, 7);
  out[11] = static_cast<uint8_t>(crc & 0xFF);
  out[12] = static_cast<uint8_t>(crc >> 8);
}

namespace detail {

constexpr size_t NibbleCount = 26;
constexpr size_t StreamBits = 1668;
constexpr size_t SkipBits = 40;

inline uint64_t codeword(uint8_t nibble) {
  static const uint64_t words[16] = {
      0x4E22C32B4067CB9AULL, 0x13CC0C1297B35573ULL, 0x8B87D00A90BBCE68ULL, 0x91C5E9CC09711458ULL,
      0x9F80C5C50429DCB2ULL, 0x289F00E74B1B2112ULL, 0x070145359B2857E2ULL, 0x3063F0AA55914948ULL,
      0xD4AF84060E3B8B26ULL, 0x80307B4E223A40BAULL, 0xC081D932855959CAULL, 0x14EB5044B627865CULL,
      0x8CC4900A34417E5EULL, 0x4C0D786D0E57100BULL, 0x2C62AA61B0CC0B7AULL, 0x32C29229F89118E2ULL};
  return words[nibble & 0x0F];
}

inline uint8_t nibbleAt(const uint8_t pkt[PacketBytes], size_t k) {
  return (k & 1) ? (pkt[k / 2] >> 4) : (pkt[k / 2] & 0x0F);
}

// Writes one stream bit; bits before SkipBits are dropped.
inline void put(uint8_t out[BodyBytes], size_t &index, uint8_t bit) {
  if (index >= SkipBits) {
    const size_t pos = index - SkipBits;
    out[pos / 8] |= static_cast<uint8_t>(bit << (7 - pos % 8));
  }
  index++;
}

}  // namespace detail

inline void body(uint8_t command, uint8_t group, uint8_t counter, uint8_t out[BodyBytes]) {
  uint8_t pkt[PacketBytes];
  packet(command, group, counter, pkt);
  memset(out, 0, BodyBytes);
  size_t index = 0;
  for (size_t k = 0; k < detail::NibbleCount; k++) {
    const uint8_t nibble = detail::nibbleAt(pkt, k);
    const uint64_t word = detail::codeword(nibble);
    for (int bit = 62; bit >= 0; bit--) detail::put(out, index, (word >> (bit + 1)) & 1);
    uint8_t boundary;
    if (k == 7) {
      boundary = 1;
    } else if (k == detail::NibbleCount - 1) {
      boundary = 0;
    } else {
      const uint8_t next = detail::nibbleAt(pkt, k + 1);
      boundary = (next == 1 || next == 7 || next == 10 || next == 11 || next == 12) ? 1 : 0;
    }
    detail::put(out, index, boundary);
    if (k == 7) {
      detail::put(out, index, 0);
      detail::put(out, index, 1);
      detail::put(out, index, 0);
      detail::put(out, index, 0);
    }
  }
}

}  // namespace RemoteFrame
