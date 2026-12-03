#include "radar.h"

#include <string.h>

namespace {
constexpr uint32_t EnergyHeader = 0xf4f3f2f1;
constexpr uint32_t EnergyFooter = 0xf8f7f6f5;
constexpr uint16_t EnergyPayloadSize = 3 + RadarGateCount * 2;

uint16_t read16(const uint8_t *bytes) {
  return bytes[0] | (static_cast<uint16_t>(bytes[1]) << 8);
}
}

bool RadarParser::push(uint8_t byte, RadarReport &report) {
  lastFourBytes_ = (lastFourBytes_ << 8) | byte;
  if (frameSize_ != 0) {
    frame_[frameSize_++] = byte;
    if (frameSize_ < sizeof(frame_)) {
      return false;
    }

    frameSize_ = 0;
    if (lastFourBytes_ == EnergyFooter && read16(frame_ + 4) == EnergyPayloadSize &&
        frame_[6] <= 1) {
      report = {};
      report.hasPresence = true;
      report.present = frame_[6] != 0;
      report.hasRange = true;
      report.rangeCm = read16(frame_ + 7);
      report.hasEnergy = true;
      for (size_t gate = 0; gate < RadarGateCount; ++gate) {
        report.energy[gate] = read16(frame_ + 9 + gate * 2);
      }
      discardLine_ = false;
      return true;
    }
    // A broken frame may end partway into the next header.
    return false;
  }

  if (lastFourBytes_ == EnergyHeader) {
    frameSize_ = 4;
    lineSize_ = 0;
    discardLine_ = true;
    return false;
  }

  if (byte == '\r' || byte == '\n') {
    line_[lineSize_] = '\0';
    const bool parsed = !discardLine_ && parseLine(report);
    lineSize_ = 0;
    discardLine_ = false;
    return parsed;
  }
  if (byte < ' ' || byte > '~' || lineSize_ == sizeof(line_) - 1) {
    discardLine_ = true;
  }
  if (!discardLine_) {
    line_[lineSize_++] = static_cast<char>(byte);
  }
  return false;
}

bool RadarParser::parseLine(RadarReport &report) {
  if (strcmp(line_, "ON") == 0 || strcmp(line_, "OFF") == 0) {
    report = {};
    report.hasPresence = true;
    report.present = line_[1] == 'N';
    return true;
  }
  if (strncmp(line_, "Range ", 6) != 0) {
    return false;
  }

  const char *digit = line_ + 6;
  uint32_t range = 0;
  while (*digit >= '0' && *digit <= '9') {
    range = range * 10 + (*digit++ - '0');
    if (range > UINT16_MAX) {
      return false;
    }
  }
  if (*digit != '\0' || digit == line_ + 6) {
    return false;
  }
  report = {};
  report.hasRange = true;
  report.rangeCm = static_cast<uint16_t>(range);
  return true;
}
