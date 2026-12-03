#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "remote_frame.h"
#include "sequencer.h"

// Decides what the garage lights should do from input events, presence and time.
// Pure logic: it returns the sequence to play and never touches the radio.
enum class LightState : uint8_t {
  Booting,
  Off,
  Bright,
  Dim,
  Jp,
  ShuttingDown,
  ShuttingDownThenJp,
  Settling,
  Lockout,
  LockoutWait,
  Paused,
  Count
};

enum class LightEvent : uint8_t { JpPressed, BypassToNormal, BypassToExtended, SequenceDone, Resume, Count };

struct LightInputs {
  uint32_t nowMs;
  bool presence;
  bool extended;
  bool sequencerIdle;
};

struct LightOutput {
  enum Kind : uint8_t { None, Start, Replace, Cancel } kind;
  Sequence sequence;
};

inline const char *lightStateName(LightState state) {
  switch (state) {
    case LightState::Booting: return "booting";
    case LightState::Off: return "off";
    case LightState::Bright: return "bright";
    case LightState::Dim: return "dim";
    case LightState::Jp: return "jp";
    case LightState::ShuttingDown: return "shutting-down";
    case LightState::ShuttingDownThenJp: return "shutting-down-then-jp";
    case LightState::Settling: return "settling";
    case LightState::Lockout: return "lockout";
    case LightState::LockoutWait: return "lockout-wait";
    case LightState::Paused: return "paused";
    case LightState::Count: return "";
  }
  return "";
}

// Namespace-scope constexpr values need no out-of-class definition when used as operands.
constexpr uint32_t NormalDimMs = 60000UL, NormalOffMs = 120000UL;
constexpr uint32_t ExtendedDimMs = 3000000UL, ExtendedOffMs = 3600000UL;
constexpr uint32_t SettlingMs = 3000UL, LockoutWaitMs = 5000UL;

class LightMachine {
 public:
  LightMachine() = default;
  LightMachine(LightState state, uint32_t idleSinceMs, uint32_t phaseSinceMs)
      : state_(state), idleSinceMs_(idleSinceMs), phaseSinceMs_(phaseSinceMs) {}

  LightOutput begin(const LightInputs &in) {
    state_ = LightState::Booting;
    idleSinceMs_ = in.nowMs;
    phaseSinceMs_ = in.nowMs;
    return tap(RemoteFrame::Off, LightOutput::Replace);
  }

  LightOutput handle(LightEvent event, const LightInputs &in) {
    const uint32_t now = in.nowMs;
    switch (state_) {
      case LightState::Booting:
        switch (event) {
          case LightEvent::JpPressed: return enterJp(now);
          case LightEvent::SequenceDone: state_ = LightState::Off; return none();
          case LightEvent::BypassToNormal:
          case LightEvent::BypassToExtended:
          case LightEvent::Resume:
          case LightEvent::Count: return none();
        }
        return none();
      case LightState::Off:
      case LightState::LockoutWait:
        switch (event) {
          case LightEvent::JpPressed: return enterJp(now);
          case LightEvent::BypassToNormal:
          case LightEvent::BypassToExtended:
          case LightEvent::SequenceDone:
          case LightEvent::Resume:
          case LightEvent::Count: return none();
        }
        return none();
      case LightState::Bright:
      case LightState::Dim:
        switch (event) {
          case LightEvent::JpPressed: return enterJp(now);
          case LightEvent::BypassToNormal: state_ = LightState::Lockout; return shutdown(LightOutput::Replace);
          case LightEvent::BypassToExtended:
          case LightEvent::SequenceDone:
          case LightEvent::Resume:
          case LightEvent::Count: return none();
        }
        return none();
      case LightState::Jp:
        switch (event) {
          case LightEvent::JpPressed: idleSinceMs_ = now; return none();
          case LightEvent::BypassToNormal: state_ = LightState::Lockout; return shutdown(LightOutput::Replace);
          case LightEvent::BypassToExtended:
          case LightEvent::SequenceDone:
          case LightEvent::Resume:
          case LightEvent::Count: return none();
        }
        return none();
      case LightState::ShuttingDown:
        switch (event) {
          case LightEvent::JpPressed: state_ = LightState::ShuttingDownThenJp; return none();
          case LightEvent::BypassToNormal: state_ = LightState::Lockout; return none();
          case LightEvent::SequenceDone:
            state_ = LightState::Settling;
            phaseSinceMs_ = now;
            return none();
          case LightEvent::BypassToExtended:
          case LightEvent::Resume:
          case LightEvent::Count: return none();
        }
        return none();
      case LightState::ShuttingDownThenJp:
        switch (event) {
          case LightEvent::BypassToNormal: state_ = LightState::Lockout; return none();
          case LightEvent::SequenceDone: {
            LightOutput out = jp(LightOutput::Start);
            state_ = LightState::Jp;
            idleSinceMs_ = now;
            phaseSinceMs_ = now;
            return out;
          }
          case LightEvent::JpPressed:
          case LightEvent::BypassToExtended:
          case LightEvent::Resume:
          case LightEvent::Count: return none();
        }
        return none();
      case LightState::Settling:
        switch (event) {
          case LightEvent::JpPressed: return enterJp(now);
          case LightEvent::BypassToNormal:
            state_ = LightState::LockoutWait;
            phaseSinceMs_ = now;
            return none();
          case LightEvent::BypassToExtended:
          case LightEvent::SequenceDone:
          case LightEvent::Resume:
          case LightEvent::Count: return none();
        }
        return none();
      case LightState::Lockout:
        switch (event) {
          case LightEvent::JpPressed: return enterJp(now);
          case LightEvent::SequenceDone:
            state_ = LightState::LockoutWait;
            phaseSinceMs_ = now;
            return none();
          case LightEvent::BypassToNormal:
          case LightEvent::BypassToExtended:
          case LightEvent::Resume:
          case LightEvent::Count: return none();
        }
        return none();
      case LightState::Paused:
        switch (event) {
          case LightEvent::JpPressed:
          case LightEvent::BypassToNormal:
          case LightEvent::Resume:
            state_ = LightState::Booting;
            idleSinceMs_ = now;
            phaseSinceMs_ = now;
            return tap(RemoteFrame::Off, LightOutput::Replace);
          case LightEvent::BypassToExtended:
          case LightEvent::SequenceDone:
          case LightEvent::Count: return none();
        }
        return none();
      case LightState::Count: return none();
    }
    return none();
  }

  LightOutput tick(const LightInputs &in) {
    const uint32_t now = in.nowMs;
    const uint32_t dimMs = in.extended ? ExtendedDimMs : NormalDimMs;
    const uint32_t offMs = in.extended ? ExtendedOffMs : NormalOffMs;
    switch (state_) {
      case LightState::Off:
        if (in.presence && in.sequencerIdle) {
          state_ = LightState::Bright;
          idleSinceMs_ = now;
          return tap(RemoteFrame::On, LightOutput::Start);
        }
        return none();
      case LightState::Bright:
      case LightState::Dim:
      case LightState::Jp: {
        if (in.presence) idleSinceMs_ = now;
        const uint32_t idle = now - idleSinceMs_;
        if (idle >= offMs && in.sequencerIdle) {
          state_ = LightState::ShuttingDown;
          return shutdown(LightOutput::Start);
        }
        if (state_ == LightState::Bright && idle >= dimMs && in.sequencerIdle) {
          state_ = LightState::Dim;
          return tap(RemoteFrame::Nightlight, LightOutput::Start);
        }
        if (state_ == LightState::Dim && in.presence && in.sequencerIdle) {
          state_ = LightState::Bright;
          return tap(RemoteFrame::Confirm, LightOutput::Start);
        }
        return none();
      }
      case LightState::Settling:
        if (in.presence && in.sequencerIdle) {
          state_ = LightState::Bright;
          idleSinceMs_ = now;
          return tap(RemoteFrame::On, LightOutput::Start);
        }
        if (now - phaseSinceMs_ >= SettlingMs && in.sequencerIdle) {
          state_ = LightState::Off;
          return tap(RemoteFrame::Off, LightOutput::Start);
        }
        return none();
      case LightState::LockoutWait:
        if (now - phaseSinceMs_ >= LockoutWaitMs && in.sequencerIdle) {
          state_ = LightState::Off;
          return tap(RemoteFrame::Off, LightOutput::Start);
        }
        return none();
      case LightState::Booting:
      case LightState::ShuttingDown:
      case LightState::ShuttingDownThenJp:
      case LightState::Lockout:
      case LightState::Paused:
      case LightState::Count: return none();
    }
    return none();
  }

  LightOutput manual(uint8_t command, uint16_t repeats, const LightInputs &in) {
    (void)in;
    state_ = LightState::Paused;
    LightOutput out;
    out.kind = LightOutput::Replace;
    memset(&out.sequence, 0, sizeof(out.sequence));
    out.sequence.steps[0].command = command;
    out.sequence.steps[0].repeats = repeats;
    out.sequence.count = 1;
    return out;
  }

  LightOutput manualCancel(const LightInputs &in) {
    (void)in;
    state_ = LightState::Paused;
    LightOutput out = none();
    out.kind = LightOutput::Cancel;
    return out;
  }

  LightState state() const { return state_; }

  uint32_t msToDeadline(const LightInputs &in) const {
    const uint32_t now = in.nowMs;
    uint32_t elapsed = 0, limit = 0;
    switch (state_) {
      case LightState::Bright:
        elapsed = now - idleSinceMs_;
        limit = in.extended ? ExtendedDimMs : NormalDimMs;
        break;
      case LightState::Dim:
      case LightState::Jp:
        elapsed = now - idleSinceMs_;
        limit = in.extended ? ExtendedOffMs : NormalOffMs;
        break;
      case LightState::Settling:
        elapsed = now - phaseSinceMs_;
        limit = SettlingMs;
        break;
      case LightState::LockoutWait:
        elapsed = now - phaseSinceMs_;
        limit = LockoutWaitMs;
        break;
      case LightState::Booting:
      case LightState::Off:
      case LightState::ShuttingDown:
      case LightState::ShuttingDownThenJp:
      case LightState::Lockout:
      case LightState::Paused:
      case LightState::Count: return 0;
    }
    return elapsed >= limit ? 0 : limit - elapsed;
  }

 private:
  static LightOutput none() {
    LightOutput out;
    out.kind = LightOutput::None;
    memset(&out.sequence, 0, sizeof(out.sequence));
    return out;
  }

  static LightOutput tap(uint8_t command, LightOutput::Kind kind) {
    LightOutput out = none();
    out.kind = kind;
    out.sequence.steps[0].command = command;
    out.sequence.steps[0].repeats = 60;
    out.sequence.count = 1;
    return out;
  }

  static LightOutput shutdown(LightOutput::Kind kind) {
    LightOutput out = none();
    out.kind = kind;
    out.sequence.steps[0].command = RemoteFrame::Confirm;
    out.sequence.steps[0].repeats = 60;
    out.sequence.steps[0].gapMs = 500;
    out.sequence.steps[1].command = RemoteFrame::Off;
    out.sequence.steps[1].repeats = 60;
    out.sequence.count = 2;
    return out;
  }

  static LightOutput jp(LightOutput::Kind kind) {
    LightOutput out = none();
    out.kind = kind;
    out.sequence.steps[0].command = RemoteFrame::Nightlight;
    out.sequence.steps[0].repeats = 60;
    out.sequence.steps[0].gapMs = 300;
    out.sequence.steps[1].command = RemoteFrame::TemperatureDown;
    out.sequence.steps[1].repeats = 1280;
    out.sequence.count = 2;
    return out;
  }

  LightOutput enterJp(uint32_t now) {
    state_ = LightState::Jp;
    idleSinceMs_ = now;
    phaseSinceMs_ = now;
    return jp(LightOutput::Replace);
  }

  LightState state_ = LightState::Booting;
  uint32_t idleSinceMs_ = 0;
  uint32_t phaseSinceMs_ = 0;
};
