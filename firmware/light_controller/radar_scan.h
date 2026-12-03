#pragma once
#include "radar_input.h"

struct RadarScan {
  RadarInput input;
  bool ot2 = false;
  bool locked = false;
  uint32_t scanAt = 0;
  uint32_t droppedReports = 0;  // parsed reports the full report queue could not take

  void accept(const RadarReport &report, uint32_t now) {
    if (!locked && !report.hasPresence) return;
    locked = true;
    input.accept(report, now);
  }

  // Retain the working route during a transaction. Wait for a fresh report
  // before accepting another command, since a mode change can reset the stream.
  void reacquire(uint32_t now) {
    locked = false;
    input.live = false;
    input.present = false;
    input.latest = {};
    scanAt = now;
  }

  bool advance(uint32_t now) {
    input.expire(now);
    if (locked ? input.live : now - scanAt < 1800) return false;
    ot2 = !ot2;
    reacquire(now);
    return true;
  }
};
