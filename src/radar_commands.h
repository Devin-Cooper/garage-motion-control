#pragma once

#include <stddef.h>
#include <stdint.h>

enum class RadarOperation { Read, Energy, Simple, Window, Gate, ResetCount };

struct RadarAction {
  RadarOperation operation;
  uint32_t values[3] = {};
};

bool parseRadarAction(const char *text, RadarAction &action);
size_t encodeRadarCommand(uint8_t *frame, uint8_t command, const uint8_t *data, size_t length);
