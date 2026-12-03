#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../light_machine.h"

using RemoteFrame::Command;

static LightInputs in(uint32_t now, bool presence = false, bool extended = false, bool idle = true) {
  LightInputs i;
  i.nowMs = now;
  i.presence = presence;
  i.extended = extended;
  i.sequencerIdle = idle;
  return i;
}

static bool seqIs(const Sequence &s, uint8_t count, const Step *steps) {
  if (s.count != count) return false;
  for (uint8_t k = 0; k < count; k++) {
    if (s.steps[k].command != steps[k].command || s.steps[k].repeats != steps[k].repeats ||
        s.steps[k].gapMs != steps[k].gapMs)
      return false;
  }
  return true;
}

static bool isTap(const LightOutput &o, LightOutput::Kind kind, uint8_t command) {
  const Step step = {command, 60, 0};
  return o.kind == kind && seqIs(o.sequence, 1, &step);
}

static bool isShutdown(const LightOutput &o, LightOutput::Kind kind) {
  const Step steps[2] = {{Command::Confirm, 60, 500}, {Command::Off, 60, 0}};
  return o.kind == kind && seqIs(o.sequence, 2, steps);
}

static bool isJp(const LightOutput &o, LightOutput::Kind kind) {
  const Step steps[2] = {{Command::Nightlight, 60, 300}, {Command::TemperatureDown, 1280, 0}};
  return o.kind == kind && seqIs(o.sequence, 2, steps);
}

static bool isNone(const LightOutput &o) { return o.kind == LightOutput::None; }

static void exhaustiveTable() {
  using S = LightState;
  static const S table[11][5] = {
      {S::Jp, S::Booting, S::Booting, S::Off, S::Booting},
      {S::Jp, S::Off, S::Off, S::Off, S::Off},
      {S::Jp, S::Lockout, S::Bright, S::Bright, S::Bright},
      {S::Jp, S::Lockout, S::Dim, S::Dim, S::Dim},
      {S::Jp, S::Lockout, S::Jp, S::Jp, S::Jp},
      {S::ShuttingDownThenJp, S::Lockout, S::ShuttingDown, S::Settling, S::ShuttingDown},
      {S::ShuttingDownThenJp, S::Lockout, S::ShuttingDownThenJp, S::Jp, S::ShuttingDownThenJp},
      {S::Jp, S::LockoutWait, S::Settling, S::Settling, S::Settling},
      {S::Jp, S::Lockout, S::Lockout, S::LockoutWait, S::Lockout},
      {S::Jp, S::LockoutWait, S::LockoutWait, S::LockoutWait, S::LockoutWait},
      {S::Booting, S::Booting, S::Paused, S::Paused, S::Booting}};
  // Expected output per cell: N none, RJ Replace JP, RO Replace Off, RS Replace Shutdown, SJ Start JP.
  enum Out { N, RJ, RO, RS, SJ };
  static const Out outs[11][5] = {
      {RJ, N, N, N, N},    // Booting
      {RJ, N, N, N, N},    // Off
      {RJ, RS, N, N, N},   // Bright
      {RJ, RS, N, N, N},   // Dim
      {N, RS, N, N, N},    // Jp
      {N, N, N, N, N},     // ShuttingDown
      {N, N, N, SJ, N},    // ShuttingDownThenJp
      {RJ, N, N, N, N},    // Settling
      {RJ, N, N, N, N},    // Lockout
      {RJ, N, N, N, N},    // LockoutWait
      {RO, RO, N, N, RO}}; // Paused
  for (int s = 0; s < 11; s++) {
    for (int e = 0; e < 5; e++) {
      LightMachine m(static_cast<LightState>(s), 0, 0);
      const LightOutput o = m.handle(static_cast<LightEvent>(e), in(1000));
      assert(m.state() == table[s][e]);
      switch (outs[s][e]) {
        case N: assert(isNone(o)); break;
        case RJ: assert(isJp(o, LightOutput::Replace)); break;
        case RO: assert(isTap(o, LightOutput::Replace, Command::Off)); break;
        case RS: assert(isShutdown(o, LightOutput::Replace)); break;
        case SJ: assert(isJp(o, LightOutput::Start)); break;
      }
    }
  }
}

static void oldBehaviourNormal() {
  LightMachine m;
  const uint32_t t0 = 1000;
  assert(isTap(m.begin(in(t0)), LightOutput::Replace, Command::Off));
  assert(m.state() == LightState::Booting);
  assert(isNone(m.handle(LightEvent::SequenceDone, in(t0))));
  assert(m.state() == LightState::Off);
  assert(isTap(m.tick(in(t0, true)), LightOutput::Start, Command::On));
  assert(m.state() == LightState::Bright);
  assert(isNone(m.tick(in(t0 + 59999))));
  assert(isTap(m.tick(in(t0 + 60000)), LightOutput::Start, Command::Nightlight));
  assert(m.state() == LightState::Dim);
  const uint32_t t1 = t0 + 61000;
  assert(isTap(m.tick(in(t1, true)), LightOutput::Start, Command::Confirm));
  assert(m.state() == LightState::Bright);
  assert(isShutdown(m.tick(in(t1 + 120000)), LightOutput::Start));
  assert(m.state() == LightState::ShuttingDown);
  const uint32_t t2 = t1 + 125000;
  assert(isNone(m.handle(LightEvent::SequenceDone, in(t2))));
  assert(m.state() == LightState::Settling);
  assert(isNone(m.tick(in(t2 + 2999))));
  assert(isTap(m.tick(in(t2 + 3000)), LightOutput::Start, Command::Off));
  assert(m.state() == LightState::Off);
}

static void oldBehaviourExtended() {
  LightMachine m;
  const uint32_t t0 = 0xFFFFFFF0u;
  m.begin(in(t0, false, true));
  m.handle(LightEvent::SequenceDone, in(t0, false, true));
  assert(isTap(m.tick(in(t0, true, true)), LightOutput::Start, Command::On));
  assert(isNone(m.tick(in(t0 + 60000, false, true))));
  assert(isNone(m.tick(in(t0 + 2999999, false, true))));
  assert(isTap(m.tick(in(t0 + 3000000, false, true)), LightOutput::Start, Command::Nightlight));
  assert(m.state() == LightState::Dim);
  assert(isNone(m.tick(in(t0 + 3599999, false, true))));
  assert(isShutdown(m.tick(in(t0 + 3600000, false, true)), LightOutput::Start));
  assert(m.state() == LightState::ShuttingDown);
}

static void continuousPresenceNeverDims() {
  LightMachine m;
  m.begin(in(0));
  m.handle(LightEvent::SequenceDone, in(0));
  assert(isTap(m.tick(in(0, true)), LightOutput::Start, Command::On));
  for (uint32_t t = 1000; t <= 600000; t += 1000) {
    assert(isNone(m.tick(in(t, true))));
    assert(m.state() == LightState::Bright);
  }
}

static void bypassOffWhileOffDoesNothing() {
  LightMachine m(LightState::Off, 0, 0);
  assert(isNone(m.handle(LightEvent::BypassToExtended, in(1000))));
  assert(isNone(m.handle(LightEvent::BypassToNormal, in(1100))));
  assert(m.state() == LightState::Off);
  assert(isTap(m.tick(in(2000, true)), LightOutput::Start, Command::On));
  for (uint32_t t = 3000; t <= 12000; t += 1000) assert(isNone(m.tick(in(t, true))));
}

static void shutdownFromDimThenOn() {
  LightMachine m(LightState::Dim, 0, 0);
  assert(isShutdown(m.handle(LightEvent::BypassToNormal, in(1000)), LightOutput::Replace));
  assert(isNone(m.handle(LightEvent::SequenceDone, in(2000))));
  assert(m.state() == LightState::LockoutWait);
  assert(isTap(m.tick(in(7000)), LightOutput::Start, Command::Off));
  assert(m.state() == LightState::Off);
  assert(isTap(m.tick(in(8000, true)), LightOutput::Start, Command::On));
}

static void jpFromOffTimesOut() {
  LightMachine m(LightState::Off, 0, 0);
  assert(isJp(m.handle(LightEvent::JpPressed, in(1000)), LightOutput::Replace));
  assert(m.state() == LightState::Jp);
  assert(isNone(m.tick(in(1000 + 119999))));
  assert(isNone(m.tick(in(101000, true))));
  assert(isNone(m.tick(in(101000 + 119999))));
  assert(m.state() == LightState::Jp);
  assert(isShutdown(m.tick(in(101000 + 120000)), LightOutput::Start));
  assert(m.state() == LightState::ShuttingDown);

  LightMachine n(LightState::Off, 0, 0);
  n.handle(LightEvent::JpPressed, in(1000));
  assert(isNone(n.tick(in(1000 + 119999))));
  assert(isShutdown(n.tick(in(1000 + 120000)), LightOutput::Start));
}

static void jpDuringShutdownKept() {
  LightMachine m(LightState::ShuttingDown, 0, 0);
  assert(isNone(m.handle(LightEvent::JpPressed, in(1000))));
  assert(m.state() == LightState::ShuttingDownThenJp);
  assert(isJp(m.handle(LightEvent::SequenceDone, in(200000)), LightOutput::Start));
  assert(m.state() == LightState::Jp);
  assert(isNone(m.tick(in(200001))));
  assert(m.state() == LightState::Jp);
}

static void manualPauses() {
  LightMachine m(LightState::Bright, 0, 0);
  const LightOutput o = m.manual(Command::BrightnessUp, 60, in(1000));
  assert(isTap(o, LightOutput::Replace, Command::BrightnessUp));
  assert(m.state() == LightState::Paused);
  assert(isNone(m.tick(in(2000, true))));
  assert(isTap(m.handle(LightEvent::Resume, in(3000)), LightOutput::Replace, Command::Off));
  assert(m.state() == LightState::Booting);
}

static void manualCancelPauses() {
  for (int s = 0; s < 11; s++) {
    LightMachine m(static_cast<LightState>(s), 0, 0);
    assert(m.manualCancel(in(1000)).kind == LightOutput::Cancel);
    assert(m.state() == LightState::Paused);
    LightMachine n(static_cast<LightState>(s), 0, 0);
    assert(n.manual(Command::Cycle, 60, in(1000)).kind == LightOutput::Replace);
    assert(n.state() == LightState::Paused);
  }
}

static void lockoutIgnoresPresence() {
  LightMachine m(LightState::Bright, 0, 0);
  assert(isShutdown(m.handle(LightEvent::BypassToNormal, in(1000, true)), LightOutput::Replace));
  assert(m.state() == LightState::Lockout);
  assert(isNone(m.tick(in(2000, true))));
  assert(isNone(m.handle(LightEvent::SequenceDone, in(3000, true))));
  assert(m.state() == LightState::LockoutWait);
  for (uint32_t t = 4000; t < 8000; t += 500) assert(isNone(m.tick(in(t, true))));
  assert(isTap(m.tick(in(8000, true)), LightOutput::Start, Command::Off));
  assert(m.state() == LightState::Off);
  assert(isTap(m.tick(in(8100, true)), LightOutput::Start, Command::On));
}

static void presenceAtBoot() {
  LightMachine m;
  m.begin(in(0, true));
  assert(isNone(m.tick(in(100, true))));
  assert(isNone(m.tick(in(5000, true))));
  assert(isNone(m.handle(LightEvent::SequenceDone, in(5100, true))));
  assert(isTap(m.tick(in(5200, true)), LightOutput::Start, Command::On));
}

static void bypassFlicked() {
  LightMachine m(LightState::Bright, 0, 0);
  int outputs = 0;
  if (!isNone(m.handle(LightEvent::BypassToNormal, in(1000)))) outputs++;
  if (!isNone(m.handle(LightEvent::BypassToExtended, in(1100)))) outputs++;
  if (!isNone(m.handle(LightEvent::BypassToNormal, in(1200)))) outputs++;
  assert(outputs == 1);
  assert(m.state() == LightState::Lockout);

  LightMachine s(LightState::Settling, 0, 0);
  assert(isNone(s.handle(LightEvent::BypassToNormal, in(1000))));
  assert(s.state() == LightState::LockoutWait);
  assert(isNone(s.handle(LightEvent::BypassToNormal, in(2000))));
  assert(isNone(s.tick(in(5999))));
  assert(isTap(s.tick(in(6000)), LightOutput::Start, Command::Off));
}

static void radarDropoutTimesOut() {
  LightMachine m(LightState::Bright, 0, 0);
  const uint32_t t = 5000;
  assert(isNone(m.tick(in(t, true))));
  assert(isNone(m.tick(in(t + 59999))));
  assert(isTap(m.tick(in(t + 60000)), LightOutput::Start, Command::Nightlight));
  assert(m.state() == LightState::Dim);
  assert(isNone(m.tick(in(t + 119999))));
  assert(isShutdown(m.tick(in(t + 120000)), LightOutput::Start));
}

static void waitsForSequencer() {
  LightMachine m(LightState::Off, 0, 0);
  assert(isNone(m.tick(in(1000, true, false, false))));
  assert(m.state() == LightState::Off);
  assert(isTap(m.tick(in(1100, true, false, true)), LightOutput::Start, Command::On));
}

static void offBeforeDim() {
  LightMachine m(LightState::Bright, 0, 0);
  assert(isShutdown(m.tick(in(130000)), LightOutput::Start));
  assert(m.state() == LightState::ShuttingDown);
}

static void deadlinesAndNames() {
  assert(LightMachine(LightState::Bright, 1000, 0).msToDeadline(in(21000)) == 40000);
  assert(LightMachine(LightState::Bright, 1000, 0).msToDeadline(in(21000, false, true)) == 2980000);
  assert(LightMachine(LightState::Bright, 0, 0).msToDeadline(in(70000)) == 0);
  assert(LightMachine(LightState::Dim, 0, 0).msToDeadline(in(70000)) == 50000);
  assert(LightMachine(LightState::Jp, 0, 0).msToDeadline(in(70000)) == 50000);
  assert(LightMachine(LightState::Settling, 0, 1000).msToDeadline(in(2000)) == 2000);
  assert(LightMachine(LightState::LockoutWait, 0, 1000).msToDeadline(in(2000)) == 4000);
  assert(LightMachine(LightState::Off, 0, 0).msToDeadline(in(2000)) == 0);
  assert(LightMachine(LightState::Paused, 0, 0).msToDeadline(in(2000)) == 0);
  assert(strcmp(lightStateName(LightState::Booting), "booting") == 0);
  assert(strcmp(lightStateName(LightState::ShuttingDownThenJp), "shutting-down-then-jp") == 0);
  assert(strcmp(lightStateName(LightState::LockoutWait), "lockout-wait") == 0);
  assert(strcmp(lightStateName(LightState::Paused), "paused") == 0);
}

int main() {
  exhaustiveTable();
  oldBehaviourNormal();
  oldBehaviourExtended();
  continuousPresenceNeverDims();
  bypassOffWhileOffDoesNothing();
  shutdownFromDimThenOn();
  jpFromOffTimesOut();
  jpDuringShutdownKept();
  manualPauses();
  manualCancelPauses();
  lockoutIgnoresPresence();
  presenceAtBoot();
  bypassFlicked();
  radarDropoutTimesOut();
  waitsForSequencer();
  offBeforeDim();
  deadlinesAndNames();
  puts("light_machine ok");
  return 0;
}
