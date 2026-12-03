#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radar.h>

namespace DetectorConfig {
constexpr uint8_t FirstGate = 0, LastGate = 12;
constexpr uint16_t Trigger[RadarGateCount] = {60000, 30000, 3000, 2000, 500, 400, 400, 300,
                                              300,   300,   300,  250,  250, 200, 200, 200};
constexpr uint8_t ReleasePercent = 75, AssertActive = 3, AssertWindow = 5;
constexpr uint32_t ReleaseMs = 2000, StaleMs = 2500, EnergyRequestIntervalMs = 5000;
}  // namespace DetectorConfig

// The gates considered and the per-gate trigger energy. Starts from the compiled-in values in
// DetectorConfig; the release percentage, assert rule and release time are not part of it.
struct DetectorSettings {
  uint8_t firstGate, lastGate;
  uint16_t trigger[RadarGateCount];

  static DetectorSettings defaults() {
    DetectorSettings s;
    s.firstGate = DetectorConfig::FirstGate;
    s.lastGate = DetectorConfig::LastGate;
    for (size_t g = 0; g < RadarGateCount; g++) s.trigger[g] = DetectorConfig::Trigger[g];
    return s;
  }

  // Gates inside 0..15, first not above last, every trigger at least 1.
  bool valid() const {
    if (firstGate > lastGate || lastGate >= RadarGateCount) return false;
    for (size_t g = 0; g < RadarGateCount; g++)
      if (trigger[g] < 1) return false;
    return true;
  }
};

struct DetectorStats {
  uint32_t frames, disagreements;
  uint8_t triggerGate;                 // gate that last asserted presence
  uint16_t triggerEnergy;
  uint16_t clearPeak[RadarGateCount];  // per-gate peak while presence is false
};

class PresenceDetector {
 public:
  PresenceDetector() : settings_(DetectorSettings::defaults()) { memset(&stats_, 0, sizeof(stats_)); }

  void report(const RadarReport &report, uint32_t nowMs) {
    expireStale(nowMs);
    lastReportMs_ = nowMs;
    haveReport_ = true;
    linkLive_ = true;
    energyMode_ = report.hasEnergy;
    if (!report.hasEnergy) {
      clearHistory();
      return;
    }
    stats_.frames++;
    if (!present_) {
      for (size_t g = 0; g < RadarGateCount; g++)
        if (report.energy[g] > stats_.clearPeak[g]) stats_.clearPeak[g] = report.energy[g];
    }
    bool active = false, aboveRelease = false;
    uint8_t firstGate = 0;
    uint16_t firstEnergy = 0;
    for (uint8_t g = settings_.firstGate; g <= settings_.lastGate; g++) {
      const uint16_t e = report.energy[g];
      if (e > settings_.trigger[g]) {
        if (!active) {
          firstGate = g;
          firstEnergy = e;
        }
        active = true;
      }
      if (e > static_cast<uint16_t>(static_cast<uint32_t>(settings_.trigger[g]) *
                                    DetectorConfig::ReleasePercent / 100))
        aboveRelease = true;
    }
    if (aboveRelease) {
      lastAboveReleaseMs_ = nowMs;
    }
    history_ = static_cast<uint8_t>(((history_ << 1) | (active ? 1 : 0)) & ((1u << DetectorConfig::AssertWindow) - 1));
    if (active && !present_ && activeCount() >= DetectorConfig::AssertActive) {
      present_ = true;
      stats_.triggerGate = firstGate;
      stats_.triggerEnergy = firstEnergy;
    }
    checkRelease(nowMs);
    if (report.hasPresence && report.present != present_) stats_.disagreements++;
  }

  const DetectorSettings &settings() const { return settings_; }

  // Replaces the triggers and gate range. Refuses invalid settings and changes nothing then. The
  // assert history restarts; presence, link state and statistics are left as they are.
  bool setSettings(const DetectorSettings &settings) {
    if (!settings.valid()) return false;
    settings_ = settings;
    clearHistory();
    return true;
  }

  void tick(uint32_t nowMs) {
    expireStale(nowMs);
    checkRelease(nowMs);
  }

  bool present() const { return present_; }
  bool linkLive() const { return linkLive_; }
  bool energyMode() const { return energyMode_; }
  bool healthy() const { return linkLive_ && energyMode_; }

  bool takeEnergyRequest(uint32_t nowMs) {
    expireStale(nowMs);
    if (!linkLive_ || energyMode_) return false;
    if (requested_ && nowMs - lastRequestMs_ < DetectorConfig::EnergyRequestIntervalMs) return false;
    requested_ = true;
    lastRequestMs_ = nowMs;
    return true;
  }

  const DetectorStats &stats() const { return stats_; }

 private:
  void expireStale(uint32_t nowMs) {
    if (haveReport_ && linkLive_ && nowMs - lastReportMs_ >= DetectorConfig::StaleMs) {
      linkLive_ = false;
      present_ = false;
      clearHistory();
    }
  }

  void checkRelease(uint32_t nowMs) {
    if (present_ && nowMs - lastAboveReleaseMs_ >= DetectorConfig::ReleaseMs) {
      present_ = false;
      clearHistory();
    }
  }

  void clearHistory() { history_ = 0; }

  uint8_t activeCount() const {
    uint8_t n = 0;
    for (uint8_t b = 0; b < DetectorConfig::AssertWindow; b++) n += (history_ >> b) & 1;
    return n;
  }

  DetectorSettings settings_;
  DetectorStats stats_;
  uint8_t history_ = 0;
  bool present_ = false;
  bool linkLive_ = false;
  bool energyMode_ = false;
  bool haveReport_ = false;
  bool requested_ = false;
  uint32_t lastReportMs_ = 0;
  uint32_t lastAboveReleaseMs_ = 0;
  uint32_t lastRequestMs_ = 0;
};
