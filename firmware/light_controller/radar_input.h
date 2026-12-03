#pragma once

#include <radar.h>

struct RadarInput {
  RadarReport latest;
  bool present = false;
  bool live = false;
  uint32_t reports = 0;
  uint32_t lastReportAt = 0;
  uint32_t lastPresenceAt = 0;

  void accept(const RadarReport &report, uint32_t now) {
    latest = report;
    lastReportAt = now;
    live = true;
    ++reports;
    if (report.hasPresence) {
      present = report.present;
      lastPresenceAt = now;
    }
  }

  void expire(uint32_t now) {
    if (now - lastPresenceAt >= 2500) present = false;
    if (now - lastReportAt >= 2500) live = false;
  }
};
