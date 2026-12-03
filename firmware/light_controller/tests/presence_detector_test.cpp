#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <radar.h>

#include "../presence_detector.h"

static RadarReport frame(uint16_t gate5 = 0, uint8_t gate = 5) {
  RadarReport r;
  r.hasEnergy = true;
  r.energy[gate] = gate5;
  return r;
}

static void single_spike_rejected() {
  PresenceDetector d;
  uint32_t t = 0;
  for (int k = 0; k < 10; k++, t += 100) d.report(frame(k == 4 ? 401 : 0), t);
  assert(!d.present());
  assert(d.healthy());
}

static void three_of_five_asserts() {
  PresenceDetector d;
  const uint16_t seq[5] = {401, 0, 401, 0, 401};
  for (int k = 0; k < 5; k++) {
    d.report(frame(seq[k]), k * 100);
    assert(d.present() == (k == 4));
  }
  assert(d.stats().triggerGate == 5);
  assert(d.stats().triggerEnergy == 401);
}

static void gate_outside_window_ignored() {
  PresenceDetector d;
  for (int k = 0; k < 10; k++) d.report(frame(60000, 13), k * 100);
  assert(!d.present());
}

static void threshold_is_exclusive() {
  PresenceDetector d;
  for (int k = 0; k < 10; k++) d.report(frame(400), k * 100);
  assert(!d.present());
  for (int k = 10; k < 13; k++) d.report(frame(401), k * 100);
  assert(d.present());
}

static void release_after_2s() {
  PresenceDetector d;
  for (int k = 0; k < 3; k++) d.report(frame(401), k * 100);
  assert(d.present());
  uint32_t last = 1000;
  for (uint32_t t = 300; t <= last; t += 100) d.report(frame(301), t);
  assert(d.present());
  for (uint32_t t = last + 100; t < last + 2000; t += 100) {
    d.report(frame(300), t);
    assert(d.present());
  }
  d.report(frame(300), last + 1999);
  assert(d.present());
  d.report(frame(300), last + 2000);
  assert(!d.present());
}

static void release_via_tick() {
  PresenceDetector d;
  for (int k = 0; k < 3; k++) d.report(frame(401), k * 100);
  d.tick(200 + 1999);
  assert(d.present());
  d.tick(200 + 2000);
  assert(!d.present());
}

static void stale_clears_history() {
  PresenceDetector d;
  d.report(frame(401), 0);
  d.report(frame(401), 100);
  d.tick(100 + 2499);
  assert(d.linkLive());
  d.tick(100 + 2500);
  assert(!d.linkLive());
  assert(!d.present());
  uint32_t t = 5000;
  d.report(frame(401), t);
  assert(d.linkLive());
  assert(!d.present());
  d.report(frame(401), t + 100);
  assert(!d.present());
  d.report(frame(401), t + 200);
  assert(d.present());
}

static void mode_loss() {
  PresenceDetector d;
  assert(!d.linkLive());
  assert(!d.takeEnergyRequest(0));
  RadarReport plain;
  plain.hasPresence = true;
  d.report(plain, 1000);
  assert(d.linkLive());
  assert(!d.energyMode());
  assert(!d.healthy());
  assert(d.takeEnergyRequest(1000));
  for (uint32_t t = 2000; t <= 5999; t += 1000) {
    d.report(plain, t);
    assert(!d.takeEnergyRequest(t));
  }
  d.report(plain, 5999);
  assert(d.linkLive());
  assert(!d.takeEnergyRequest(1000 + 4999));
  d.report(plain, 6000);
  assert(d.takeEnergyRequest(1000 + 5000));
  assert(!d.takeEnergyRequest(6001));
  d.report(frame(0), 6100);
  assert(d.healthy());
  assert(!d.takeEnergyRequest(20000));
}

static void quiet_after_release_does_not_assert() {
  for (int viaTick = 0; viaTick < 2; viaTick++) {
    PresenceDetector d;
    for (int k = 0; k < 3; k++) d.report(frame(401), k * 100);
    assert(d.present());
    const uint8_t gate = d.stats().triggerGate;
    const uint16_t energy = d.stats().triggerEnergy;
    if (viaTick) {
      d.tick(2200);
      assert(!d.present());
      d.report(frame(0), 2400);
    } else {
      d.report(frame(0), 2400);
      assert(!d.present());
    }
    d.report(frame(0), 2500);
    assert(!d.present());
    assert(d.stats().triggerGate == gate);
    assert(d.stats().triggerEnergy == energy);
  }
}

static void active_after_release_needs_three() {
  for (int viaTick = 0; viaTick < 2; viaTick++) {
    PresenceDetector d;
    for (int k = 0; k < 3; k++) d.report(frame(401), k * 100);
    if (viaTick) d.tick(2200);
    else d.report(frame(0), 2400);
    assert(!d.present());
    d.report(frame(401), 2450);
    assert(!d.present());
    d.report(frame(401), 2500);
    assert(!d.present());
    d.report(frame(401), 2550);
    assert(d.present());
  }
}

static void report_after_gap_clears_presence() {
  PresenceDetector d;
  for (int k = 0; k < 3; k++) d.report(frame(401), k * 100);
  assert(d.present());
  // No tick in between; the first report after the gap must expire the link first.
  d.report(frame(0), 200 + 2500);
  assert(!d.present());
  d.report(frame(401), 2800);
  assert(!d.present());
}

static void gate0_release_threshold() {
  PresenceDetector d;
  for (int k = 0; k < 3; k++) d.report(frame(60001, 0), k * 100);
  assert(d.present());
  assert(d.stats().triggerGate == 0);
  d.report(frame(45001, 0), 1000);
  d.report(frame(45000, 0), 1100);
  d.report(frame(45000, 0), 1000 + 1999);
  assert(d.present());
  d.report(frame(45000, 0), 1000 + 2000);
  assert(!d.present());
}

static void mode_loss_clears_history() {
  PresenceDetector d;
  d.report(frame(401), 0);
  d.report(frame(401), 100);
  RadarReport plain;
  d.report(plain, 200);
  d.report(frame(401), 300);
  assert(!d.present());
}

static void stats() {
  PresenceDetector d;
  d.report(frame(100), 0);
  d.report(frame(250), 100);
  d.report(frame(150), 200);
  RadarReport plain;
  d.report(plain, 300);
  assert(d.stats().frames == 3);
  assert(d.stats().clearPeak[5] == 250);
  RadarReport r = frame(0);
  r.hasPresence = true;
  r.present = true;  // detector says not present
  d.report(r, 400);
  assert(d.stats().disagreements == 1);
  r.present = false;
  d.report(r, 500);
  assert(d.stats().disagreements == 1);
  assert(d.stats().frames == 5);
}

static void defaults_match_compiled_table() {
  const DetectorSettings s = DetectorSettings::defaults();
  assert(s.valid());
  assert(s.firstGate == DetectorConfig::FirstGate && s.lastGate == DetectorConfig::LastGate);
  for (size_t g = 0; g < RadarGateCount; g++) assert(s.trigger[g] == DetectorConfig::Trigger[g]);
  PresenceDetector d;
  assert(!memcmp(&d.settings(), &s, sizeof(s)));
}

// Gate 5 energy 1000 for three frames: the same frames under two settings.
static bool asserts_with_gate5_trigger(uint16_t trigger) {
  PresenceDetector d;
  DetectorSettings s = DetectorSettings::defaults();
  s.trigger[5] = trigger;
  assert(d.setSettings(s));
  for (int k = 0; k < 3; k++) d.report(frame(1000), k * 100);
  return d.present();
}

static void raised_trigger_blocks() {
  assert(asserts_with_gate5_trigger(300));
  assert(!asserts_with_gate5_trigger(5000));
}

static void lower_trigger_asserts() {
  // Gate 5 energy 350 is below the default 400 and above a lowered 300.
  PresenceDetector base, lowered;
  DetectorSettings s = DetectorSettings::defaults();
  s.trigger[5] = 300;
  assert(lowered.setSettings(s));
  for (int k = 0; k < 3; k++) {
    base.report(frame(350), k * 100);
    lowered.report(frame(350), k * 100);
  }
  assert(!base.present());
  assert(lowered.present());
  assert(lowered.stats().triggerGate == 5);
}

static void range_limits_gates() {
  DetectorSettings s = DetectorSettings::defaults();
  s.firstGate = 6;
  s.lastGate = 8;
  PresenceDetector d;
  assert(d.setSettings(s));
  for (int k = 0; k < 10; k++) d.report(frame(60000, 5), k * 100);  // below the range
  assert(!d.present());
  for (int k = 10; k < 20; k++) d.report(frame(60000, 9), k * 100);  // above the range
  assert(!d.present());
  for (int k = 20; k < 23; k++) d.report(frame(60000, 7), k * 100);
  assert(d.present());
}

static void invalid_settings_refused() {
  PresenceDetector d;
  const DetectorSettings before = d.settings();
  DetectorSettings s = DetectorSettings::defaults();
  s.firstGate = 8;
  s.lastGate = 7;
  assert(!s.valid() && !d.setSettings(s));
  s = DetectorSettings::defaults();
  s.lastGate = 16;
  assert(!s.valid() && !d.setSettings(s));
  s = DetectorSettings::defaults();
  s.trigger[3] = 0;
  assert(!s.valid() && !d.setSettings(s));
  assert(!memcmp(&d.settings(), &before, sizeof(before)));
  for (int k = 0; k < 3; k++) d.report(frame(401), k * 100);  // default behaviour unchanged
  assert(d.present());
}

static void settings_change_clears_history() {
  PresenceDetector d;
  d.report(frame(401), 0);
  d.report(frame(401), 100);
  assert(d.setSettings(DetectorSettings::defaults()));
  d.report(frame(401), 200);
  assert(!d.present());  // two earlier hits no longer count
}

static void settings_change_keeps_presence_state() {
  PresenceDetector d;
  for (int k = 0; k < 3; k++) d.report(frame(401), k * 100);
  assert(d.present());
  const uint32_t frames = d.stats().frames;
  DetectorSettings s = DetectorSettings::defaults();
  s.trigger[5] = 399;
  assert(d.setSettings(s));
  assert(d.present());
  assert(d.linkLive());
  assert(d.stats().frames == frames);
  d.report(frame(401), 300);
  assert(d.present());
}

static void release_follows_new_trigger() {
  PresenceDetector d;
  DetectorSettings s = DetectorSettings::defaults();
  s.trigger[5] = 1000;  // release level 750
  assert(d.setSettings(s));
  for (int k = 0; k < 3; k++) d.report(frame(1001), k * 100);
  assert(d.present());
  // 350 is above the old release level (300) but below the new one (750).
  for (uint32_t t = 300; t < 300 + 1900; t += 100) {
    d.report(frame(350), t);
    assert(d.present());
  }
  d.report(frame(350), 200 + 2000);
  assert(!d.present());
}

// Present through gate 5, then the range moves to exclude gate 5 while it stays loud: presence
// releases after the normal release time from the last in-range energy, and does not stick.
static void range_change_releases_excluded_gate() {
  PresenceDetector d;
  for (int k = 0; k < 3; k++) d.report(frame(5000, 5), k * 100);
  assert(d.present());
  DetectorSettings s = DetectorSettings::defaults();
  s.firstGate = 6;
  assert(d.setSettings(s));
  // Gate 5 keeps reporting far above its trigger; the last in-range energy was at 200.
  for (uint32_t t = 300; t < 200 + DetectorConfig::ReleaseMs; t += 100) {
    d.report(frame(5000, 5), t);
    assert(d.present());
  }
  d.report(frame(5000, 5), 200 + DetectorConfig::ReleaseMs);
  assert(!d.present());
  for (uint32_t t = 2300; t < 10000; t += 100) {
    d.report(frame(5000, 5), t);
    assert(!d.present());
  }
}

int main() {
  single_spike_rejected();
  three_of_five_asserts();
  gate_outside_window_ignored();
  threshold_is_exclusive();
  release_after_2s();
  release_via_tick();
  stale_clears_history();
  mode_loss();
  quiet_after_release_does_not_assert();
  active_after_release_needs_three();
  report_after_gap_clears_presence();
  gate0_release_threshold();
  mode_loss_clears_history();
  stats();
  defaults_match_compiled_table();
  raised_trigger_blocks();
  lower_trigger_asserts();
  range_limits_gates();
  invalid_settings_refused();
  settings_change_clears_history();
  settings_change_keeps_presence_state();
  release_follows_new_trigger();
  range_change_releases_excluded_gate();
  puts("presence_detector ok");
  return 0;
}
