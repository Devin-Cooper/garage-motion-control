#include "radar_commands.h"

#include <string.h>

bool parseRadarAction(const char *text, RadarAction &action) {
  if (strcmp(text, "read") == 0) {
    action.operation = RadarOperation::Read;
    return true;
  }
  if (strcmp(text, "mode energy") == 0) {
    action.operation = RadarOperation::Energy;
    return true;
  }
  if (strcmp(text, "mode simple") == 0) {
    action.operation = RadarOperation::Simple;
    return true;
  }
  if (strcmp(text, "reset-count") == 0) {
    action.operation = RadarOperation::ResetCount;
    return true;
  }

  const bool window = strncmp(text, "window ", 7) == 0;
  if (!window && strncmp(text, "gate ", 5) != 0) {
    return false;
  }
  text += window ? 7 : 5;
  for (auto &value : action.values) {
    if (*text < '0' || *text > '9') {
      return false;
    }
    value = 0;
    do {
      const uint32_t digit = *text++ - '0';
      if (value > (UINT32_MAX - digit) / 10) {
        return false;
      }
      value = value * 10 + digit;
    } while (*text >= '0' && *text <= '9');
    const char separator = &value == &action.values[2] ? '\0' : ' ';
    if (*text++ != separator) {
      return false;
    }
  }
  action.operation = window ? RadarOperation::Window : RadarOperation::Gate;
  return window ? action.values[0] < action.values[1] && action.values[1] <= 15 &&
                      action.values[2] <= UINT16_MAX
                : action.values[0] < 16;
}

size_t encodeRadarCommand(uint8_t *frame, uint8_t command, const uint8_t *data, size_t length) {
  const uint8_t header[] = {0xfd, 0xfc, 0xfb, 0xfa, static_cast<uint8_t>(length + 2), 0, command, 0};
  const uint8_t footer[] = {4, 3, 2, 1};
  memcpy(frame, header, sizeof(header));
  if (length) {
    memcpy(frame + sizeof(header), data, length);
  }
  memcpy(frame + sizeof(header) + length, footer, sizeof(footer));
  return sizeof(header) + length + sizeof(footer);
}
