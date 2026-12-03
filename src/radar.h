#pragma once

#include <stddef.h>
#include <stdint.h>

constexpr size_t RadarGateCount = 16;

struct RadarReport {
  bool hasPresence = false;
  bool present = false;
  bool hasRange = false;
  uint16_t rangeCm = 0;
  bool hasEnergy = false;
  uint16_t energy[RadarGateCount] = {};
};

class RadarParser {
 public:
  bool push(uint8_t byte, RadarReport &report);

 private:
  bool parseLine(RadarReport &report);
  char line_[32] = {};
  size_t lineSize_ = 0;
  bool discardLine_ = false;
  uint8_t frame_[45] = {};
  size_t frameSize_ = 0;
  uint32_t lastFourBytes_ = 0;
};

