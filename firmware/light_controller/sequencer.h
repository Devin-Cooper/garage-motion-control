#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "remote_frame.h"

// Plays a short list of remote-button steps as repeated radio frames, timed from
// polled microsecond timestamps. Never blocks.
struct Step {
  uint8_t command;
  uint16_t repeats;
  uint16_t gapMs;
};

struct Sequence {
  Step steps[3];
  uint8_t count;
};

struct RadioPort {
  void (*beginFrame)(const uint8_t *body);  // body stays valid until frameDone() is true
  bool (*frameDone)();
  void (*reset)();
};

class Sequencer {
 public:
  enum class State : uint8_t { Idle, Sending, Gap };
  static constexpr uint32_t FrameIntervalUs = 3906, WatchdogUs = 10000;

  explicit Sequencer(RadioPort radio) : radio_(radio) {
    memset(&seq_, 0, sizeof(seq_));
    memset(&pending_, 0, sizeof(pending_));
    memset(body_, 0, sizeof(body_));
  }

  bool start(const Sequence &sequence, uint32_t nowUs) {
    if (state_ != State::Idle) return false;
    replace(sequence, nowUs);
    return true;
  }

  void replace(const Sequence &sequence, uint32_t nowUs) {
    (void)nowUs;
    cancelled_ = false;
    if (inFlight_) {
      pending_ = sequence;
      hasPending_ = true;
      return;
    }
    adopt(sequence);
  }

  void cancel() {
    hasPending_ = false;
    if (inFlight_) {
      cancelled_ = true;
    } else {
      state_ = State::Idle;
    }
  }

  bool poll(uint32_t nowUs) {
    if (inFlight_) {
      if (radio_.frameDone()) {
        inFlight_ = false;
      } else if (nowUs - frameStart_ >= WatchdogUs) {
        radio_.reset();
        faults_++;
        inFlight_ = false;
      } else {
        return false;
      }
      // A frame just ended.
      if (cancelled_) {
        cancelled_ = false;
        state_ = State::Idle;
        return false;
      }
      if (hasPending_) {
        hasPending_ = false;
        adopt(pending_);
      }
    }

    switch (state_) {
      case State::Idle:
        return false;
      case State::Gap:
        if (nowUs - gapStart_ < static_cast<uint32_t>(seq_.steps[stepIndex_].gapMs) * 1000UL) return false;
        return advance();
      case State::Sending:
        if (remaining_ == 0) {
          const uint16_t gapMs = seq_.steps[stepIndex_].gapMs;
          if (gapMs == 0) return advance();
          state_ = State::Gap;
          gapStart_ = nowUs;
          return false;
        }
        if (hasPrevFrame_ && nowUs - frameStart_ < FrameIntervalUs) return false;
        radio_.beginFrame(body_);
        frameStart_ = nowUs;
        hasPrevFrame_ = true;
        inFlight_ = true;
        remaining_--;
        return false;
    }
    return false;
  }

  State state() const { return state_; }
  uint8_t step() const { return state_ == State::Idle ? 0 : stepIndex_; }
  uint8_t counter() const { return counter_; }
  uint32_t faults() const { return faults_; }
  bool frameInFlight() const { return inFlight_; }

 private:
  void adopt(const Sequence &sequence) {
    seq_ = sequence;
    if (seq_.count > 3) seq_.count = 3;
    if (seq_.count == 0) {
      state_ = State::Idle;
      return;
    }
    stepIndex_ = 0;
    loadStep();
    state_ = State::Sending;
  }

  void loadStep() {
    const Step &s = seq_.steps[stepIndex_];
    remaining_ = s.repeats;
    RemoteFrame::body(s.command, 0, counter_, body_);
    counter_++;
  }

  // Moves to the next step; returns true when the sequence has run to its end.
  bool advance() {
    stepIndex_++;
    if (stepIndex_ >= seq_.count) {
      stepIndex_ = 0;
      state_ = State::Idle;
      return true;
    }
    loadStep();
    state_ = State::Sending;
    return false;
  }

  RadioPort radio_;
  Sequence seq_;
  Sequence pending_;
  uint8_t stepIndex_ = 0;
  uint16_t remaining_ = 0;
  alignas(4) uint8_t body_[RemoteFrame::BodyBytes];  // radio EasyDMA source
  uint32_t frameStart_ = 0;
  uint32_t gapStart_ = 0;
  bool hasPrevFrame_ = false;
  bool inFlight_ = false;
  bool hasPending_ = false;
  bool cancelled_ = false;
  State state_ = State::Idle;
  uint8_t counter_ = 0;
  uint32_t faults_ = 0;
};
