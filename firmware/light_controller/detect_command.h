#pragma once
// Parsers for the detector and link console commands. Pure: no Arduino dependency.

#include <stdint.h>
#include <string.h>

#include "presence_detector.h"

// Accepts exactly `remote on` and `remote off`. Leaves `on` unchanged when it refuses.
inline bool parseRemote(const char *text, bool &on) {
  if (text == nullptr) return false;
  if (!strcmp(text, "remote on")) {
    on = true;
    return true;
  }
  if (!strcmp(text, "remote off")) {
    on = false;
    return true;
  }
  return false;
}

// Where the active detector settings came from.
enum class SettingsSource : uint8_t { Defaults, Overrides, Saved };

enum class DetectOp : uint8_t { Show, Gate, Range, Save, Defaults };
// Gate: a is the gate, b the trigger. Range: a is the first gate, b the last. Others use neither.
struct DetectAction {
  DetectOp op;
  uint16_t a, b;
};

namespace DetectParse {
// Reads decimal digits only (no sign, no space, no hex) up to `max`, advances past them.
inline bool number(const char *&p, uint32_t max, uint16_t &out) {
  if (*p < '0' || *p > '9') return false;
  uint32_t value = 0;
  while (*p >= '0' && *p <= '9') {
    value = value * 10 + static_cast<uint32_t>(*p - '0');
    if (value > max) return false;
    p++;
  }
  out = static_cast<uint16_t>(value);
  return true;
}
inline bool space(const char *&p) {
  if (*p != ' ') return false;
  p++;
  return true;
}
}  // namespace DetectParse

// `text` is the line after "detect ". Accepts exactly show, gate N TRIGGER, range FIRST LAST,
// save and defaults. Leaves `out` unchanged when it refuses.
inline bool parseDetect(const char *text, DetectAction &out) {
  if (text == nullptr) return false;
  DetectAction action = {DetectOp::Show, 0, 0};
  if (!strcmp(text, "show")) action.op = DetectOp::Show;
  else if (!strcmp(text, "save")) action.op = DetectOp::Save;
  else if (!strcmp(text, "defaults")) action.op = DetectOp::Defaults;
  else if (!strncmp(text, "gate ", 5)) {
    const char *p = text + 5;
    if (!DetectParse::number(p, RadarGateCount - 1, action.a) || !DetectParse::space(p) ||
        !DetectParse::number(p, 65535, action.b) || *p || action.b < 1)
      return false;
    action.op = DetectOp::Gate;
  } else if (!strncmp(text, "range ", 6)) {
    const char *p = text + 6;
    if (!DetectParse::number(p, RadarGateCount - 1, action.a) || !DetectParse::space(p) ||
        !DetectParse::number(p, RadarGateCount - 1, action.b) || *p || action.a > action.b)
      return false;
    action.op = DetectOp::Range;
  } else return false;
  out = action;
  return true;
}

// Applies Gate, Range or Defaults to `settings`. False, with `settings` unchanged, for Show and
// Save (the caller handles those) or when the result would be invalid.
inline bool applyDetect(const DetectAction &action, DetectorSettings &settings) {
  DetectorSettings next = settings;
  switch (action.op) {
    case DetectOp::Gate:
      if (action.a >= RadarGateCount) return false;
      next.trigger[action.a] = action.b;
      break;
    case DetectOp::Range:
      next.firstGate = static_cast<uint8_t>(action.a);
      next.lastGate = static_cast<uint8_t>(action.b);
      break;
    case DetectOp::Defaults: next = DetectorSettings::defaults(); break;
    case DetectOp::Show:
    case DetectOp::Save: return false;
  }
  if (!next.valid()) return false;
  settings = next;
  return true;
}
