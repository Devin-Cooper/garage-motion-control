#include <Arduino.h>
#include <ctype.h>

#include "radar.h"
#include "radar_control.h"

namespace {
constexpr uint8_t EnterConfig = 0xff;
constexpr uint8_t ExitConfig = 0xfe;
constexpr uint8_t ReadVersion = 0x00;
constexpr uint8_t ReadParameters = 0x08;
constexpr uint8_t WriteParameters = 0x07;
constexpr uint8_t SetMode = 0x12;
constexpr uint16_t WindowRegisters[] = {0, 1, 4};

struct Reply {
  uint8_t bytes[60];
  size_t length;
};

uint32_t readLittleEndian(const uint8_t *bytes, size_t length) {
  uint32_t value = 0;
  for (size_t i = 0; i < length; ++i) {
    value |= static_cast<uint32_t>(bytes[i]) << (i * 8);
  }
  return value;
}

bool exchange(Stream &port, uint8_t command, const uint8_t *data, size_t length,
              Reply &reply) {
  uint8_t request[30];
  port.write(request, encodeRadarCommand(request, command, data, length));
  const uint32_t started = millis();
  uint8_t frame[64];
  size_t count = 0;
  uint32_t tail = 0;
  while (millis() - started < 350) {
    const int byte = port.read();
    if (byte < 0) {
      delay(1);
      continue;
    }
    tail = (tail << 8) | static_cast<uint8_t>(byte);
    if (!count) {
      if (tail == 0xfdfcfbfa) {
        count = 4;
      }
      continue;
    }
    frame[count++] = byte;
    if (count == 6 && (frame[4] < 4 || frame[4] > 54 || frame[5] != 0)) {
      count = 0;
    }
    if (count >= 10 && count == static_cast<size_t>(frame[4]) + 10) {
      count = 0;
      if (tail != 0x04030201 || frame[6] != command || frame[7] != 1) {
        continue;
      }
      reply.length = frame[4] - 4;
      memcpy(reply.bytes, frame + 10, reply.length);
      return readLittleEndian(frame + 8, 2) == 0;
    }
  }
  return false;
}

bool parameters(Stream &port, const uint16_t *registers, uint32_t *values, size_t count,
                bool write = false) {
  uint8_t payload[18];
  size_t length = 0;
  for (size_t i = 0; i < count; ++i) {
    payload[length++] = registers[i] & 0xff;
    payload[length++] = registers[i] >> 8;
    if (write) {
      for (size_t byte = 0; byte < 4; ++byte) {
        payload[length++] = (values[i] >> (byte * 8)) & 0xff;
      }
    }
  }
  Reply reply;
  if (!exchange(port, write ? WriteParameters : ReadParameters, payload, length, reply)) {
    return false;
  }
  if (!write) {
    if (reply.length != count * 4) {
      return false;
    }
    for (size_t i = 0; i < count; ++i) {
      values[i] = readLittleEndian(reply.bytes + i * 4, 4);
    }
  }
  return true;
}

bool firmwareVersion(Stream &port, char (&version)[24]) {
  Reply reply;
  if (!exchange(port, ReadVersion, nullptr, 0, reply) || reply.length < 3) {
    return false;
  }
  const size_t length = readLittleEndian(reply.bytes, 2);
  if (length == 0 || length >= sizeof(version) || length + 2 > reply.length) {
    return false;
  }
  for (size_t i = 0; i < length; ++i) {
    const char byte = reply.bytes[i + 2];
    version[i] = isalnum(static_cast<unsigned char>(byte)) || byte == '.' ? byte : '_';
  }
  version[length] = '\0';
  return true;
}

bool readSettings(Stream &port, char *result, size_t capacity) {
  char version[24];
  uint32_t window[3];
  if (!firmwareVersion(port, version) || !parameters(port, WindowRegisters, window, 3)) {
    return false;
  }
  int used = snprintf(result, capacity, "ok firmware=%s min=%lu max=%lu hold_s=%lu gates=", version,
                      static_cast<unsigned long>(window[0]), static_cast<unsigned long>(window[1]),
                      static_cast<unsigned long>(window[2]));
  for (uint16_t gate = 0; gate < RadarGateCount; ++gate) {
    const uint16_t registers[] = {static_cast<uint16_t>(0x10 + gate), static_cast<uint16_t>(0x20 + gate)};
    uint32_t thresholds[2];
    if (used < 0 || static_cast<size_t>(used) >= capacity ||
        !parameters(port, registers, thresholds, 2)) {
      return false;
    }
    const int added = snprintf(result + used, capacity - used, "%s%u:%lu/%lu", gate ? "," : "",
                               static_cast<unsigned>(gate), static_cast<unsigned long>(thresholds[0]),
                               static_cast<unsigned long>(thresholds[1]));
    if (added < 0 || static_cast<size_t>(added) >= capacity - used) {
      return false;
    }
    used += added;
  }
  return true;
}
}

void controlRadar(Stream &port, const RadarAction &action, char *result, size_t capacity) {
  const uint8_t protocol[] = {2, 0};
  Reply reply;
  if (!exchange(port, EnterConfig, protocol, sizeof(protocol), reply)) {
    exchange(port, ExitConfig, nullptr, 0, reply);
    snprintf(result, capacity, "error no configuration acknowledgement; check controller TX to radar RX and radar TX to controller RX");
    return;
  }

  bool success = false;
  const char *message = "error radar rejected the command or did not reply";
  switch (action.operation) {
    case RadarOperation::Read:
      success = readSettings(port, result, capacity);
      break;
    case RadarOperation::Energy:
    case RadarOperation::Simple: {
      const bool energy = action.operation == RadarOperation::Energy;
      char version[24];
      unsigned major = 0, minor = 0, patch = 0;
      if (energy && (!firmwareVersion(port, version) ||
          sscanf(version + (version[0] == 'v' || version[0] == 'V'), "%u.%u.%u",
                 &major, &minor, &patch) != 3 ||
          (major <= 1 && (major == 0 || minor < 5 || (minor == 5 && patch < 4))))) {
        message = "error energy mode requires confirmed firmware 1.5.4 or newer";
        break;
      }
      const uint8_t payload[] = {0, 0, static_cast<uint8_t>(energy ? 4 : 100), 0, 0, 0};
      success = exchange(port, SetMode, payload, sizeof(payload), reply);
      if (success) {
        snprintf(result, capacity, "ok %s mode acknowledged; check the live stream",
                 energy ? "energy" : "simple");
      }
      break;
    }
    case RadarOperation::Window:
    case RadarOperation::Gate: {
      const uint16_t gateRegisters[] = {static_cast<uint16_t>(0x10 + action.values[0]),
                                        static_cast<uint16_t>(0x20 + action.values[0])};
      const bool window = action.operation == RadarOperation::Window;
      const uint16_t *registers = window ? WindowRegisters : gateRegisters;
      const size_t count = window ? 3 : 2;
      const uint32_t *requested = window ? action.values : action.values + 1;
      uint32_t values[3];
      memcpy(values, requested, count * sizeof(*values));
      success = parameters(port, registers, values, count, true) &&
                parameters(port, registers, values, count) &&
                memcmp(values, requested, count * sizeof(*values)) == 0;
      message = "error write could not be verified; read settings before retrying";
      if (success) {
        snprintf(result, capacity, "ok settings written and read back");
      }
      break;
    }
    case RadarOperation::ResetCount:
      break;
  }

  if (!exchange(port, ExitConfig, nullptr, 0, reply)) {
    snprintf(result, capacity, "error exit acknowledgement missing; read settings before retrying");
  } else if (!success) {
    snprintf(result, capacity, "%s", message);
  }
}
