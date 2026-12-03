#pragma once
// The saved-settings record: one board's detector settings (and on the primary the remote-enabled
// flag) as 40 bytes for one flash page. Pure: no Arduino dependency and no flash access.
//
// Layout, little-endian: 0 version, 1 role, 2 first gate, 3 last gate, 4..35 the 16 triggers as u16,
// 36 remote-enabled flag (0 or 1; always 0 in a secondary record), 37 zero, 38..39 CRC-16/KERMIT
// over bytes 0..37, low byte first.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radar.h>

#include "light_machine.h"
#include "presence_detector.h"
#include "remote_frame.h"

namespace SettingsRecord {
constexpr uint8_t Version = 1, RolePrimary = 1, RoleSecondary = 2;
constexpr size_t Bytes = 40;  // version, role, first, last, 16 triggers, remote flag, one zero pad, check

constexpr size_t TriggerAt = 4, FlagAt = TriggerAt + 2 * RadarGateCount, PadAt = FlagAt + 1, CheckAt = PadAt + 1;
static_assert(CheckAt + 2 == Bytes, "record layout must fill exactly Bytes");

struct Values {
  DetectorSettings detector;
  bool remoteEnabled;
};

inline void encode(uint8_t role, const Values &in, uint8_t out[Bytes]) {
  out[0] = Version;
  out[1] = role;
  out[2] = in.detector.firstGate;
  out[3] = in.detector.lastGate;
  for (size_t g = 0; g < RadarGateCount; g++) {
    out[TriggerAt + 2 * g] = static_cast<uint8_t>(in.detector.trigger[g] & 0xFF);
    out[TriggerAt + 2 * g + 1] = static_cast<uint8_t>(in.detector.trigger[g] >> 8);
  }
  out[FlagAt] = role == RolePrimary && in.remoteEnabled ? 1 : 0;
  out[PadAt] = 0;
  const uint16_t crc = RemoteFrame::crc16Kermit(out, CheckAt);
  out[CheckAt] = static_cast<uint8_t>(crc & 0xFF);
  out[CheckAt + 1] = static_cast<uint8_t>(crc >> 8);
}

enum class Load : uint8_t { Ok, Blank, BadVersion, BadRole, BadRange, BadCheck };

// Checks, in order: erased page, check value, version, role, ranges. `out` is untouched unless Ok.
inline Load decode(const uint8_t in[Bytes], uint8_t role, Values &out) {
  bool blank = true;
  for (size_t i = 0; i < Bytes; i++)
    if (in[i] != 0xFF) blank = false;
  if (blank) return Load::Blank;
  const uint16_t crc = RemoteFrame::crc16Kermit(in, CheckAt);
  if (in[CheckAt] != static_cast<uint8_t>(crc & 0xFF) || in[CheckAt + 1] != static_cast<uint8_t>(crc >> 8))
    return Load::BadCheck;
  if (in[0] != Version) return Load::BadVersion;
  if (in[1] != role) return Load::BadRole;
  Values next;
  next.detector.firstGate = in[2];
  next.detector.lastGate = in[3];
  for (size_t g = 0; g < RadarGateCount; g++)
    next.detector.trigger[g] =
        static_cast<uint16_t>(in[TriggerAt + 2 * g] | static_cast<uint16_t>(in[TriggerAt + 2 * g + 1]) << 8);
  next.remoteEnabled = in[FlagAt] == 1;
  const uint8_t maxFlag = role == RolePrimary ? 1 : 0;  // a secondary record always stores 0
  if (!next.detector.valid() || in[FlagAt] > maxFlag || in[PadAt] != 0) return Load::BadRange;
  out = next;
  return Load::Ok;
}

inline const char *loadName(Load load) {
  switch (load) {
    case Load::Ok: return "ok";
    case Load::Blank: return "blank";
    case Load::BadVersion: return "bad_version";
    case Load::BadRole: return "bad_role";
    case Load::BadRange: return "bad_range";
    case Load::BadCheck: return "bad_check";
  }
  return "";
}

// true only when the sequencer is idle and the state is Off, Bright, Dim or Jp
inline bool saveAllowed(LightState state, bool sequencerIdle) {
  if (!sequencerIdle) return false;
  switch (state) {
    case LightState::Off:
    case LightState::Bright:
    case LightState::Dim:
    case LightState::Jp: return true;
    case LightState::Booting:
    case LightState::ShuttingDown:
    case LightState::ShuttingDownThenJp:
    case LightState::Settling:
    case LightState::Lockout:
    case LightState::LockoutWait:
    case LightState::Paused:
    case LightState::Count: return false;
  }
  return false;
}
// Keeps flash saves at least SpacingMs apart on one board, so several `detect save` lines in one
// pass (USB and link) cannot stack their stalls. Counts every attempt, successful or not.
class SaveGate {
 public:
  static constexpr uint32_t SpacingMs = 2000;

  // true if no save has been attempted, or SpacingMs has passed since the last attempt
  bool allowed(uint32_t nowMs) const { return !attempted_ || nowMs - lastMs_ >= SpacingMs; }

  // call immediately before settingsSave
  void attempted(uint32_t nowMs) {
    attempted_ = true;
    lastMs_ = nowMs;
  }

 private:
  bool attempted_ = false;
  uint32_t lastMs_ = 0;
};
}  // namespace SettingsRecord
