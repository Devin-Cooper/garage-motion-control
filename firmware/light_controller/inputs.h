#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "light_machine.h"

class Debouncer {
 public:
  enum class Edge : uint8_t { None, Activated, Released };
  static constexpr uint32_t SettleMs = 35;

  Debouncer(bool initialLevel, uint32_t nowMs) : level_(initialLevel), raw_(initialLevel), rawSinceMs_(nowMs) {}

  Edge update(bool raw, uint32_t nowMs) {
    if (raw != raw_) {
      raw_ = raw;
      rawSinceMs_ = nowMs;
    }
    if (raw_ != level_ && nowMs - rawSinceMs_ >= SettleMs) {
      level_ = raw_;
      return level_ ? Edge::Activated : Edge::Released;
    }
    return Edge::None;
  }

  bool level() const { return level_; }

 private:
  bool level_;
  bool raw_;
  uint32_t rawSinceMs_;
};

// JP held at power-up: decides once whether this boot uses the saved settings. Not pressed at
// start-up uses them at once; pressed, it waits for a release that has held for
// Debouncer::SettleMs (use them) or HoldMs still pressed (ignore them). A bounce shorter than
// SettleMs decides nothing. Never waits itself: the caller asks each pass until it is not Pending.
class BootHold {
 public:
  static constexpr uint32_t HoldMs = 500;
  enum class Decision : uint8_t { Pending, UseSaved, IgnoreSaved };

  BootHold(bool jpPressedAtStart, uint32_t nowMs)
      : decision_(jpPressedAtStart ? Decision::Pending : Decision::UseSaved), startMs_(nowMs) {}

  // Sticky once decided.
  Decision update(bool jpPressed, uint32_t nowMs) {
    if (decision_ != Decision::Pending) return decision_;
    if (!jpPressed) {
      if (!releasing_) {
        releasing_ = true;
        releasedSinceMs_ = nowMs;
      }
      if (nowMs - releasedSinceMs_ >= Debouncer::SettleMs) decision_ = Decision::UseSaved;
    } else {
      releasing_ = false;
      if (nowMs - startMs_ >= HoldMs) decision_ = Decision::IgnoreSaved;
    }
    return decision_;
  }

 private:
  Decision decision_;
  uint32_t startMs_;
  bool releasing_ = false;       // JP has read released on every update since releasedSinceMs_
  uint32_t releasedSinceMs_ = 0;
};

class EventQueue {
 public:
  static constexpr uint8_t Capacity = 8;

  bool push(LightEvent event) {
    if (count_ == Capacity) {
      dropped_++;
      return false;
    }
    events_[(head_ + count_) % Capacity] = event;
    count_++;
    return true;
  }

  bool pop(LightEvent &event) {
    if (count_ == 0) return false;
    event = events_[head_];
    head_ = (head_ + 1) % Capacity;
    count_--;
    return true;
  }

  bool full() const { return count_ == Capacity; }
  uint32_t dropped() const { return dropped_; }

 private:
  LightEvent events_[Capacity] = {};
  uint8_t head_ = 0;
  uint8_t count_ = 0;
  uint32_t dropped_ = 0;
};
