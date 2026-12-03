#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../inputs.h"
#include "../settings_record.h"

using SettingsRecord::Load;
using SettingsRecord::Values;
using Decision = BootHold::Decision;

static Values sample(bool remoteEnabled) {
  Values v;
  v.detector.firstGate = 2;
  v.detector.lastGate = 11;
  for (size_t g = 0; g < RadarGateCount; g++) v.detector.trigger[g] = static_cast<uint16_t>(1000 + 257 * g);
  v.detector.trigger[15] = 65535;
  v.remoteEnabled = remoteEnabled;
  return v;
}

static bool same(const Values &a, const Values &b) {
  return a.detector.firstGate == b.detector.firstGate && a.detector.lastGate == b.detector.lastGate &&
         !memcmp(a.detector.trigger, b.detector.trigger, sizeof(a.detector.trigger)) &&
         a.remoteEnabled == b.remoteEnabled;
}

// A marker value decode must leave alone unless it returns Ok.
static Values marker() {
  Values v;
  v.detector = DetectorSettings::defaults();
  v.detector.trigger[0] = 4242;
  v.remoteEnabled = true;
  return v;
}

static void recheck(uint8_t record[SettingsRecord::Bytes]) {
  const uint16_t crc = RemoteFrame::crc16Kermit(record, SettingsRecord::Bytes - 2);
  record[SettingsRecord::Bytes - 2] = static_cast<uint8_t>(crc & 0xFF);
  record[SettingsRecord::Bytes - 1] = static_cast<uint8_t>(crc >> 8);
}

static void record_round_trip() {
  uint8_t record[SettingsRecord::Bytes];
  const Values primary = sample(false);
  SettingsRecord::encode(SettingsRecord::RolePrimary, primary, record);
  assert(record[0] == SettingsRecord::Version);
  assert(record[1] == SettingsRecord::RolePrimary);
  assert(record[2] == 2 && record[3] == 11);
  assert(record[4] == (1000 & 0xFF) && record[5] == (1000 >> 8));  // little-endian
  assert(record[36] == 0 && record[37] == 0);
  Values out = marker();
  assert(SettingsRecord::decode(record, SettingsRecord::RolePrimary, out) == Load::Ok);
  assert(same(out, primary));

  const Values primaryOn = sample(true);
  SettingsRecord::encode(SettingsRecord::RolePrimary, primaryOn, record);
  assert(record[36] == 1);
  out = marker();
  out.remoteEnabled = false;
  assert(SettingsRecord::decode(record, SettingsRecord::RolePrimary, out) == Load::Ok);
  assert(same(out, primaryOn));

  // A secondary record always stores the flag as 0.
  SettingsRecord::encode(SettingsRecord::RoleSecondary, primaryOn, record);
  assert(record[1] == SettingsRecord::RoleSecondary);
  assert(record[36] == 0);
  out = marker();
  assert(SettingsRecord::decode(record, SettingsRecord::RoleSecondary, out) == Load::Ok);
  assert(same(out, sample(false)));
}

static void blank_page_is_blank() {
  uint8_t record[SettingsRecord::Bytes];
  memset(record, 0xFF, sizeof(record));
  Values out = marker();
  assert(SettingsRecord::decode(record, SettingsRecord::RolePrimary, out) == Load::Blank);
  assert(same(out, marker()));
  assert(!strcmp(SettingsRecord::loadName(Load::Blank), "blank"));
}

static void every_bit_flip_rejected() {
  uint8_t good[SettingsRecord::Bytes];
  SettingsRecord::encode(SettingsRecord::RolePrimary, sample(true), good);
  for (size_t bit = 0; bit < SettingsRecord::Bytes * 8; bit++) {
    uint8_t record[SettingsRecord::Bytes];
    memcpy(record, good, sizeof(record));
    record[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    Values out = marker();
    assert(SettingsRecord::decode(record, SettingsRecord::RolePrimary, out) == Load::BadCheck);
    assert(same(out, marker()));
  }
  assert(!strcmp(SettingsRecord::loadName(Load::BadCheck), "bad_check"));
}

static void wrong_role_rejected() {
  uint8_t record[SettingsRecord::Bytes];
  SettingsRecord::encode(SettingsRecord::RoleSecondary, sample(false), record);
  Values out = marker();
  assert(SettingsRecord::decode(record, SettingsRecord::RolePrimary, out) == Load::BadRole);
  assert(same(out, marker()));
  SettingsRecord::encode(SettingsRecord::RolePrimary, sample(false), record);
  assert(SettingsRecord::decode(record, SettingsRecord::RoleSecondary, out) == Load::BadRole);
  record[1] = 7;
  recheck(record);
  assert(SettingsRecord::decode(record, SettingsRecord::RolePrimary, out) == Load::BadRole);
  assert(same(out, marker()));
  assert(!strcmp(SettingsRecord::loadName(Load::BadRole), "bad_role"));
}

static void wrong_version_rejected() {
  uint8_t record[SettingsRecord::Bytes];
  SettingsRecord::encode(SettingsRecord::RolePrimary, sample(false), record);
  record[0] = 2;
  recheck(record);
  Values out = marker();
  assert(SettingsRecord::decode(record, SettingsRecord::RolePrimary, out) == Load::BadVersion);
  record[0] = 0;
  recheck(record);
  assert(SettingsRecord::decode(record, SettingsRecord::RolePrimary, out) == Load::BadVersion);
  assert(same(out, marker()));
  assert(!strcmp(SettingsRecord::loadName(Load::BadVersion), "bad_version"));
}

static void out_of_range_values_rejected() {
  uint8_t good[SettingsRecord::Bytes], record[SettingsRecord::Bytes];
  SettingsRecord::encode(SettingsRecord::RolePrimary, sample(false), good);
  Values out = marker();

  memcpy(record, good, sizeof(record));  // first gate above last
  record[2] = 12;
  record[3] = 11;
  recheck(record);
  assert(SettingsRecord::decode(record, SettingsRecord::RolePrimary, out) == Load::BadRange);

  memcpy(record, good, sizeof(record));  // a trigger of 0
  record[4 + 2 * 5] = 0;
  record[4 + 2 * 5 + 1] = 0;
  recheck(record);
  assert(SettingsRecord::decode(record, SettingsRecord::RolePrimary, out) == Load::BadRange);

  memcpy(record, good, sizeof(record));  // last gate past 15
  record[3] = 16;
  recheck(record);
  assert(SettingsRecord::decode(record, SettingsRecord::RolePrimary, out) == Load::BadRange);

  memcpy(record, good, sizeof(record));  // remote flag neither 0 nor 1
  record[36] = 2;
  recheck(record);
  assert(SettingsRecord::decode(record, SettingsRecord::RolePrimary, out) == Load::BadRange);

  uint8_t secondary[SettingsRecord::Bytes];  // a secondary record with the remote flag set
  SettingsRecord::encode(SettingsRecord::RoleSecondary, sample(false), secondary);
  secondary[36] = 1;
  recheck(secondary);
  assert(SettingsRecord::decode(secondary, SettingsRecord::RoleSecondary, out) == Load::BadRange);

  memcpy(record, good, sizeof(record));  // pad byte not zero
  record[37] = 1;
  recheck(record);
  assert(SettingsRecord::decode(record, SettingsRecord::RolePrimary, out) == Load::BadRange);

  assert(same(out, marker()));
  assert(!strcmp(SettingsRecord::loadName(Load::BadRange), "bad_range"));
  assert(!strcmp(SettingsRecord::loadName(Load::Ok), "ok"));
}

static void save_refused_when_busy() {
  const LightState refused[] = {LightState::Booting,  LightState::ShuttingDown, LightState::ShuttingDownThenJp,
                                LightState::Settling, LightState::Lockout,      LightState::LockoutWait,
                                LightState::Paused};
  for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
    assert(!SettingsRecord::saveAllowed(refused[i], true));
    assert(!SettingsRecord::saveAllowed(refused[i], false));
  }
  assert(!SettingsRecord::saveAllowed(LightState::Bright, false));
  const LightState allowed[] = {LightState::Off, LightState::Bright, LightState::Dim, LightState::Jp};
  for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
    assert(SettingsRecord::saveAllowed(allowed[i], true));
    assert(!SettingsRecord::saveAllowed(allowed[i], false));
  }
  assert(!SettingsRecord::saveAllowed(LightState::Count, true));
}

static void not_pressed_uses_saved_at_once() {
  BootHold hold(false, 1000);
  assert(hold.update(false, 1000) == Decision::UseSaved);
  BootHold later(false, 1000);
  assert(later.update(true, 1001) == Decision::UseSaved);  // a press after start-up changes nothing
}

static void released_before_500_uses_saved() {
  BootHold hold(true, 1000);
  assert(hold.update(true, 1000) == Decision::Pending);
  assert(hold.update(true, 1250) == Decision::Pending);
  assert(hold.update(true, 1498) == Decision::Pending);
  assert(hold.update(false, 1499) == Decision::Pending);  // released at 499 ms, not yet settled
  assert(hold.update(false, 1520) == Decision::Pending);  // past 500 ms but released: still waiting
  assert(hold.update(false, 1533) == Decision::Pending);
  assert(hold.update(false, 1534) == Decision::UseSaved);  // settled for 35 ms

  BootHold late(true, 1000);  // a release beginning at 490 ms that holds decides at 525 ms
  assert(late.update(false, 1490) == Decision::Pending);
  assert(late.update(false, 1524) == Decision::Pending);
  assert(late.update(false, 1525) == Decision::UseSaved);

  const uint32_t base = 0xFFFFFF00u;  // across the clock wrap
  BootHold wrapped(true, base);
  assert(wrapped.update(true, base + 300) == Decision::Pending);
  assert(wrapped.update(false, base + 499) == Decision::Pending);
  assert(wrapped.update(false, base + 534) == Decision::UseSaved);
}

static void bounce_does_not_release() {
  BootHold hold(true, 0);
  assert(hold.update(true, 50) == Decision::Pending);
  assert(hold.update(false, 100) == Decision::Pending);  // one released sample
  assert(hold.update(true, 110) == Decision::Pending);   // pressed again
  for (uint32_t t = 111; t < 500; t++) assert(hold.update(true, t) == Decision::Pending);
  assert(hold.update(true, 500) == Decision::IgnoreSaved);
}

static void release_must_settle() {
  BootHold hold(true, 0);
  assert(hold.update(true, 50) == Decision::Pending);
  for (uint32_t t = 100; t < 135; t++) assert(hold.update(false, t) == Decision::Pending);
  assert(hold.update(false, 135) == Decision::UseSaved);
}

static void first_save_allowed() {
  SettingsRecord::SaveGate gate;
  assert(gate.allowed(0));
  assert(gate.allowed(123456));
}

static void second_save_within_2000_refused() {
  SettingsRecord::SaveGate gate;
  gate.attempted(10000);
  assert(!gate.allowed(10000));
  assert(!gate.allowed(11999));
  assert(gate.allowed(12000));
  gate.attempted(12000);
  assert(!gate.allowed(13999));
  assert(gate.allowed(14000));
}

static void save_gate_across_rollover() {
  SettingsRecord::SaveGate gate;
  const uint32_t base = 0xFFFFFF00u;
  gate.attempted(base);
  assert(!gate.allowed(base + 100));  // wrapped to 0x64
  assert(!gate.allowed(base + 1999));
  assert(gate.allowed(base + 2000));
}

static void held_500_ignores_saved() {
  BootHold hold(true, 1000);
  assert(hold.update(true, 1499) == Decision::Pending);
  assert(hold.update(true, 1500) == Decision::IgnoreSaved);

  const uint32_t base = 0xFFFFFF00u;
  BootHold wrapped(true, base);
  assert(wrapped.update(true, base + 499) == Decision::Pending);
  assert(wrapped.update(true, base + 500) == Decision::IgnoreSaved);

  BootHold late(true, 1000);  // a pass that comes late, still pressed, decides at once
  assert(late.update(true, 3000) == Decision::IgnoreSaved);
}

static void decision_is_sticky() {
  BootHold ignored(true, 0);
  assert(ignored.update(true, 500) == Decision::IgnoreSaved);
  assert(ignored.update(false, 501) == Decision::IgnoreSaved);
  assert(ignored.update(true, 100000) == Decision::IgnoreSaved);

  BootHold released(true, 0);
  assert(released.update(false, 100) == Decision::Pending);
  assert(released.update(false, 135) == Decision::UseSaved);
  assert(released.update(true, 200) == Decision::UseSaved);
  assert(released.update(true, 900) == Decision::UseSaved);

  BootHold never(false, 0);
  assert(never.update(false, 0) == Decision::UseSaved);
  assert(never.update(true, 600) == Decision::UseSaved);
}

// A release that bounces back to pressed starts its 35 ms again from the next release.
static void release_bounce_restarts_settle() {
  BootHold hold(true, 1000);
  assert(hold.update(false, 1010) == Decision::Pending);  // released
  assert(hold.update(true, 1020) == Decision::Pending);   // bounced back
  assert(hold.update(false, 1040) == Decision::Pending);  // released again
  assert(hold.update(false, 1046) == Decision::Pending);  // 36 ms after the first release, 6 after this one
  assert(hold.update(false, 1074) == Decision::Pending);
  assert(hold.update(false, 1075) == Decision::UseSaved);
}

int main() {
  record_round_trip();
  blank_page_is_blank();
  every_bit_flip_rejected();
  wrong_role_rejected();
  wrong_version_rejected();
  out_of_range_values_rejected();
  save_refused_when_busy();
  not_pressed_uses_saved_at_once();
  released_before_500_uses_saved();
  held_500_ignores_saved();
  decision_is_sticky();
  bounce_does_not_release();
  release_must_settle();
  release_bounce_restarts_settle();
  first_save_allowed();
  second_save_within_2000_refused();
  save_gate_across_rollover();
  puts("settings_record ok");
  return 0;
}
