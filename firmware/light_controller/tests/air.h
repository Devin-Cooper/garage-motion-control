#pragma once
// Simulated lossy radio air between one SecondaryLink and one PrimaryLink.
// Deterministic: the same seed gives the same faults. Corruption flips one to
// three distinct bits and leaves the packet's own check alone, standing in for
// damage the hardware CRC missed.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../link_secondary.h"

struct AirCounts {
  uint32_t sent, dropped, corrupted, duplicated, delayed, lost;  // lost: delay queue full
};

struct Air {
  uint32_t seed;
  uint8_t dropPercent, corruptPercent, duplicatePercent, delayPercent;
  bool deaf;          // the primary hears nothing
  bool garbage;       // random bytes reach the primary instead of the secondary's polls
  bool faultPolls;    // faults apply to polls
  bool faultAnswers;  // faults apply to answers
  AirCounts toPrimary, toSecondary;

  Air(uint32_t seedIn, SecondaryLink &secondary, PrimaryLink &primary)
      : seed(seedIn), dropPercent(0), corruptPercent(0), duplicatePercent(0), delayPercent(0), deaf(false),
        garbage(false), faultPolls(true), faultAnswers(true), secondary_(secondary), primary_(primary) {
    memset(&toPrimary, 0, sizeof(toPrimary));
    memset(&toSecondary, 0, sizeof(toSecondary));
    memset(queue_, 0, sizeof(queue_));
    state_ = seedIn ? seedIn : 0x9E3779B9u;
  }

  PrimaryStatus primaryStatus = {};

  // The secondary transmits one poll.
  void sendPoll(const uint8_t *payload, size_t length, uint32_t nowMs) {
    if (garbage) {
      uint8_t buf[LinkFrame::MaxPayload];
      const size_t n = next() % (LinkFrame::MaxPayload + 1);
      for (size_t i = 0; i < n; i++) buf[i] = static_cast<uint8_t>(next());
      toPrimary.sent++;
      deliverToPrimary(buf, n, nowMs);
      return;
    }
    carry(false, toPrimary, faultPolls, payload, length, nowMs);
  }

  // Delivers every delayed packet that has come due.
  void service(uint32_t nowMs) {
    for (size_t i = 0; i < QueueSize; i++) {
      if (!queue_[i].used || nowMs - queue_[i].sentMs < queue_[i].delayMs) continue;
      Entry e = queue_[i];
      queue_[i].used = false;
      if (e.toSecondary) secondary_.receive(e.bytes, e.length, -50, nowMs);
      else deliverToPrimary(e.bytes, e.length, nowMs);
    }
  }

 private:
  static const size_t QueueSize = 64;
  struct Entry {
    bool used, toSecondary;
    uint32_t sentMs, delayMs;
    size_t length;
    uint8_t bytes[LinkFrame::MaxPayload];
  };

  uint32_t next() {  // xorshift32
    state_ ^= state_ << 13;
    state_ ^= state_ >> 17;
    state_ ^= state_ << 5;
    return state_;
  }
  bool chance(uint8_t percent) { return next() % 100 < percent; }

  void deliverToPrimary(const uint8_t *bytes, size_t length, uint32_t nowMs) {
    if (deaf) return;
    uint8_t answer[LinkFrame::MaxPayload];
    const size_t n = primary_.receive(bytes, length, -50, nowMs, primaryStatus, answer);
    if (n > 0) primary_.noteAnswerSent();  // the air takes every answer, as the radio would
    if (n > 0) carry(true, toSecondary, faultAnswers, answer, n, nowMs);
  }

  void carry(bool toSecondaryDir, AirCounts &counts, bool faulty, const uint8_t *payload, size_t length,
             uint32_t nowMs) {
    counts.sent++;
    uint8_t buf[LinkFrame::MaxPayload];
    memcpy(buf, payload, length);
    unsigned copies = 1;
    if (faulty) {
      if (chance(dropPercent)) {
        counts.dropped++;
        return;
      }
      if (chance(corruptPercent) && length > 0) {
        counts.corrupted++;
        const unsigned flips = 1 + next() % 3;
        const uint32_t bits = static_cast<uint32_t>(length) * 8;
        uint32_t chosen[3];
        for (unsigned f = 0; f < flips; f++) {
          uint32_t bit;
          bool again;
          do {
            bit = next() % bits;
            again = false;
            for (unsigned k = 0; k < f; k++) again = again || chosen[k] == bit;
          } while (again);
          chosen[f] = bit;
          buf[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
        }
      }
      if (chance(duplicatePercent)) {
        counts.duplicated++;
        copies = 2;
      }
    }
    for (unsigned c = 0; c < copies; c++) {
      if (faulty && chance(delayPercent)) {
        counts.delayed++;
        enqueue(toSecondaryDir, buf, length, nowMs, 30 + next() % 271);
      } else if (toSecondaryDir) {
        secondary_.receive(buf, length, -50, nowMs);
      } else {
        deliverToPrimary(buf, length, nowMs);
      }
    }
  }

  void enqueue(bool toSecondaryDir, const uint8_t *bytes, size_t length, uint32_t nowMs, uint32_t delayMs) {
    for (size_t i = 0; i < QueueSize; i++) {
      if (queue_[i].used) continue;
      queue_[i].used = true;
      queue_[i].toSecondary = toSecondaryDir;
      queue_[i].sentMs = nowMs;
      queue_[i].delayMs = delayMs;
      queue_[i].length = length;
      memcpy(queue_[i].bytes, bytes, length);
      return;
    }
    (toSecondaryDir ? toSecondary : toPrimary).lost++;
  }

  SecondaryLink &secondary_;
  PrimaryLink &primary_;
  uint32_t state_;
  Entry queue_[QueueSize];
};
