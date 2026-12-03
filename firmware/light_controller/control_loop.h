#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radar.h>

#include "inputs.h"
#include "light_machine.h"
#include "presence_detector.h"
#include "sequencer.h"
#include "status_light.h"

struct RawInputs {
  bool jpPressed;
  bool bypassExtended;
};

// Joins the pure units and fixes the order of one loop pass. Never blocks and never
// touches hardware other than through the RadioPort it is given.
class ControlLoop {
  friend struct ControlLoopProbe;  // native tests only: reaches apply() and pushes events; not used by firmware

 public:
  typedef void (*Log)(uint32_t nowMs, const char *from, const char *to, const char *cause);

  ControlLoop(RadioPort radio, RawInputs initial, uint32_t nowMs, uint32_t nowUs)
      : sequencer_(radio), bypass_(initial.bypassExtended, nowMs), jp_(initial.jpPressed, nowMs) {
    apply(machine_.begin(inputs(nowMs)), nowUs);
  }

  void radarReport(const RadarReport &report, uint32_t nowMs) { detector_.report(report, nowMs); }

  void pass(uint32_t nowMs, uint32_t nowUs, RawInputs raw) {
    // 1. A finished sequence goes straight to the machine, ahead of any queued input.
    if (sequencer_.poll(nowUs)) dispatch(LightEvent::SequenceDone, "SequenceDone", nowMs, nowUs);

    // 2. Debounce inputs: bypass first, then JP.
    const Debouncer::Edge bypassEdge = bypass_.update(raw.bypassExtended, nowMs);
    if (bypassEdge == Debouncer::Edge::Released) events_.push(LightEvent::BypassToNormal);
    if (bypassEdge == Debouncer::Edge::Activated) events_.push(LightEvent::BypassToExtended);
    if (jp_.update(raw.jpPressed, nowMs) == Debouncer::Edge::Activated) events_.push(LightEvent::JpPressed);

    // 2b. A pause started over the link ends by itself: the same Resume event as `resume`, raised
    // once. Leaving Paused any other way disarms it, so it can never fire later (even after the
    // clock wraps). A full queue leaves it armed for the next pass; room is checked first, so a
    // waiting resume never counts in dropped_events.
    if (linkPause_) {
      if (machine_.state() != LightState::Paused) linkPause_ = false;
      else if (nowMs - lastLinkCommandMs_ >= LinkPauseMs && !events_.full()) {
        events_.push(LightEvent::Resume);
        linkPause_ = false;
      }
    }

    // 3. At most one queued event per pass.
    LightEvent event;
    if (events_.pop(event)) dispatch(event, eventName(event), nowMs, nowUs);

    // 4. Presence time-outs.
    detector_.tick(nowMs);

    // 5. Time-driven transitions.
    const LightState before = machine_.state();
    apply(machine_.tick(inputs(nowMs)), nowUs);
    logChange(before, nowMs, "tick");
  }

  // A pause started by a link command ends by itself after this long with no further link command.
  static constexpr uint32_t LinkPauseMs = 300000;

  // fromLink: the command came over the link. The origin of the most recent manual command decides
  // whether the pause ends by itself (link) or waits for resume, JP or bypass (USB).
  void manual(uint8_t command, uint16_t repeats, uint32_t nowMs, uint32_t nowUs, bool fromLink = false) {
    const LightState before = machine_.state();
    apply(machine_.manual(command, repeats, inputs(nowMs)), nowUs);
    armLinkPause(fromLink, nowMs);
    logChange(before, nowMs, "manual");
  }

  void manualCancel(uint32_t nowMs, uint32_t nowUs, bool fromLink = false) {
    const LightState before = machine_.state();
    apply(machine_.manualCancel(inputs(nowMs)), nowUs);
    armLinkPause(fromLink, nowMs);
    logChange(before, nowMs, "manual");
  }

  // Any command taken from the link, manual or not, restarts the link pause's 5 minutes.
  void linkCommandSeen(uint32_t nowMs) { lastLinkCommandMs_ = nowMs; }

  void resume() { events_.push(LightEvent::Resume); }

  // Called each pass before pass(); merged with the local detector's presence.
  void setRemotePresence(bool present) { remotePresent_ = present; }

  const LightMachine &machine() const { return machine_; }
  const Sequencer &sequencer() const { return sequencer_; }
  PresenceDetector &detector() { return detector_; }
  const EventQueue &events() const { return events_; }
  uint32_t rejectedStarts() const { return rejectedStarts_; }
  uint32_t msToDeadline(uint32_t nowMs) const { return machine_.msToDeadline(inputs(nowMs)); }
  bool jpLevel() const { return jp_.level(); }
  bool bypassExtended() const { return bypass_.level(); }
  Rgb colour(uint32_t nowMs) const {
    return statusColour(machine_.state(), detector_.healthy(), bypass_.level(), nowMs);
  }

  void setLog(Log log) { log_ = log; }

 private:
  LightInputs inputs(uint32_t nowMs) const {
    LightInputs in;
    in.nowMs = nowMs;
    in.presence = detector_.present() || remotePresent_;
    in.extended = bypass_.level();
    in.sequencerIdle = sequencer_.state() == Sequencer::State::Idle;
    return in;
  }

  void dispatch(LightEvent event, const char *cause, uint32_t nowMs, uint32_t nowUs) {
    const LightState before = machine_.state();
    apply(machine_.handle(event, inputs(nowMs)), nowUs);
    logChange(before, nowMs, cause);
  }

  void apply(const LightOutput &out, uint32_t nowUs) {
    switch (out.kind) {
      case LightOutput::Start:
        if (!sequencer_.start(out.sequence, nowUs)) rejectedStarts_++;
        break;
      case LightOutput::Replace: sequencer_.replace(out.sequence, nowUs); break;
      case LightOutput::Cancel: sequencer_.cancel(); break;
      case LightOutput::None: break;
    }
  }

  void armLinkPause(bool fromLink, uint32_t nowMs) {
    linkPause_ = fromLink;
    if (fromLink) lastLinkCommandMs_ = nowMs;
  }

  void logChange(LightState before, uint32_t nowMs, const char *cause) {
    const LightState after = machine_.state();
    if (log_ && after != before) log_(nowMs, lightStateName(before), lightStateName(after), cause);
  }

  static const char *eventName(LightEvent event) {
    switch (event) {
      case LightEvent::JpPressed: return "JpPressed";
      case LightEvent::BypassToNormal: return "BypassToNormal";
      case LightEvent::BypassToExtended: return "BypassToExtended";
      case LightEvent::SequenceDone: return "SequenceDone";
      case LightEvent::Resume: return "Resume";
      case LightEvent::Count: return "";
    }
    return "";
  }

  Sequencer sequencer_;
  LightMachine machine_;
  Debouncer bypass_;
  Debouncer jp_;
  PresenceDetector detector_;
  EventQueue events_;
  uint32_t rejectedStarts_ = 0;
  bool remotePresent_ = false;
  bool linkPause_ = false;  // the current pause was started over the link and ends by itself
  uint32_t lastLinkCommandMs_ = 0;
  Log log_ = nullptr;
};
