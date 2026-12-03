#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../control_loop.h"
#include "../log_rows.h"
#include "fake_radio.h"

// ---- log capture ----
struct LogEntry {
  uint32_t ms;
  char from[32], to[32], cause[32];
};
static LogEntry logs[64];
static size_t logCount;

static void logFn(uint32_t nowMs, const char *from, const char *to, const char *cause) {
  assert(logCount < 64);
  LogEntry &e = logs[logCount++];
  e.ms = nowMs;
  strncpy(e.from, from, sizeof(e.from) - 1);
  strncpy(e.to, to, sizeof(e.to) - 1);
  strncpy(e.cause, cause, sizeof(e.cause) - 1);
  e.from[sizeof(e.from) - 1] = e.to[sizeof(e.to) - 1] = e.cause[sizeof(e.cause) - 1] = 0;
}

static bool logIs(size_t i, const char *from, const char *to, const char *cause) {
  return i < logCount && strcmp(logs[i].from, from) == 0 && strcmp(logs[i].to, to) == 0 &&
         strcmp(logs[i].cause, cause) == 0;
}

// Identifies the remote command of recorded frame i by matching its body hash.
static int commandAt(size_t i) {
  static const uint8_t cmds[] = {RemoteFrame::Nightlight, RemoteFrame::Cycle,         RemoteFrame::Confirm,
                                 RemoteFrame::TemperatureDown, RemoteFrame::TemperatureUp, RemoteFrame::BrightnessUp,
                                 RemoteFrame::BrightnessDown,  RemoteFrame::On,           RemoteFrame::Off};
  for (size_t c = 0; c < sizeof(cmds); c++) {
    for (int counter = 0; counter < 256; counter++) {
      uint8_t b[RemoteFrame::BodyBytes];
      RemoteFrame::body(cmds[c], 0, static_cast<uint8_t>(counter), b);
      uint32_t h = 2166136261u;
      for (size_t k = 0; k < RemoteFrame::BodyBytes; k++) h = (h ^ b[k]) * 16777619u;
      if (h == fake::records[i].hash) return cmds[c];
    }
  }
  return -1;
}

// Drives a ControlLoop one millisecond per pass.
struct Rig {
  ControlLoop loop;
  RawInputs raw;
  uint32_t ms;
  bool feed;  // energy frames with gate 5 at 1000 every 100 ms

  Rig(RawInputs initial, bool feedEnergy) : loop(fake::port(), initial, 0, 0), raw(initial), ms(0), feed(feedEnergy) {
    loop.setLog(logFn);
  }

  void pass() {
    fake::nowUs = ms * 1000;
    if (feed && ms % 100 == 0) {
      RadarReport r;
      r.hasEnergy = true;
      r.energy[5] = 1000;
      loop.radarReport(r, ms);
    }
    loop.pass(ms, ms * 1000, raw);
    ms++;
  }

  void run(uint32_t count) {
    for (uint32_t i = 0; i < count; i++) pass();
  }

  void runUntil(LightState state, uint32_t limit) {
    for (uint32_t i = 0; i < limit && loop.machine().state() != state; i++) pass();
    assert(loop.machine().state() == state);
  }
};

static void bootInNormalNoShutdown() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  rig.run(10000);
  assert(rig.loop.machine().state() == LightState::Off);
  assert(fake::count == 60);
  for (size_t i = 0; i < fake::count; i++) assert(commandAt(i) == RemoteFrame::Off);
  assert(logCount == 1);
  assert(logIs(0, "booting", "off", "SequenceDone"));
}

static void doneBeforeInput() {
  // Dry run to learn the pass on which the boot sequence completes.
  fake::clear();
  logCount = 0;
  uint32_t doneMs = 0;
  {
    Rig dry(RawInputs{false, false}, false);
    dry.runUntil(LightState::Off, 2000);
    doneMs = dry.ms - 1;
  }
  assert(doneMs > 35);

  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  while (rig.ms < doneMs) {
    if (rig.ms == doneMs - 35) rig.raw.jpPressed = true;
    rig.pass();
    assert(rig.loop.machine().state() == LightState::Booting);
  }
  rig.pass();  // the pass on which the last frame completes and the JP debounce settles
  assert(rig.loop.machine().state() == LightState::Jp);
  assert(logCount == 2);
  assert(logIs(0, "booting", "off", "SequenceDone"));
  assert(logIs(1, "off", "jp", "JpPressed"));

  rig.run(8000);
  assert(rig.loop.machine().state() == LightState::Jp);
  assert(logCount == 2);
  assert(fake::count == 60 + 60 + 1280);
  assert(commandAt(59) == RemoteFrame::Off);
  assert(commandAt(60) == RemoteFrame::Nightlight);
  assert(commandAt(119) == RemoteFrame::Nightlight);
  assert(commandAt(120) == RemoteFrame::TemperatureDown);
  assert(commandAt(fake::count - 1) == RemoteFrame::TemperatureDown);
  assert(rig.loop.jpLevel());
}

static void bypassBeforeJp() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, true}, true);
  rig.runUntil(LightState::Bright, 2000);
  rig.run(1000);  // let the On tap finish
  assert(rig.loop.machine().state() == LightState::Bright);
  assert(rig.loop.sequencer().state() == Sequencer::State::Idle);
  assert(rig.loop.bypassExtended());
  const size_t logBefore = logCount;

  rig.raw.jpPressed = true;
  rig.raw.bypassExtended = false;
  rig.run(35);
  assert(rig.loop.machine().state() == LightState::Bright);
  rig.pass();  // both debounces settle; the bypass event is handled first
  assert(rig.loop.machine().state() == LightState::Lockout);
  assert(!rig.loop.bypassExtended());
  assert(rig.loop.jpLevel());
  rig.pass();
  assert(rig.loop.machine().state() == LightState::Jp);
  assert(logCount == logBefore + 2);
  assert(logIs(logBefore, "bright", "lockout", "BypassToNormal"));
  assert(logIs(logBefore + 1, "lockout", "jp", "JpPressed"));
}

static void oneEventPerPass() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  rig.runUntil(LightState::Off, 2000);
  rig.run(100);
  rig.loop.manual(RemoteFrame::Confirm, 5, rig.ms, rig.ms * 1000);
  assert(rig.loop.machine().state() == LightState::Paused);

  rig.raw.jpPressed = true;
  rig.run(35);
  assert(rig.loop.machine().state() == LightState::Paused);
  rig.loop.resume();
  assert(rig.loop.machine().state() == LightState::Paused);  // resume only queues
  rig.pass();  // JpPressed is pushed; Resume is popped first
  assert(rig.loop.machine().state() == LightState::Booting);
  rig.pass();  // JpPressed is popped
  assert(rig.loop.machine().state() == LightState::Jp);
}

static void endToEnd() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, true);
  const uint32_t stopMs = 3000;
  uint32_t releaseMs = 0;
  bool released = false;
  while (rig.ms < stopMs) rig.pass();
  rig.feed = false;
  const uint32_t endMs = stopMs + 135000;
  while (rig.ms < endMs) {
    rig.pass();
    if (!released && !rig.loop.detector().present()) {
      released = true;
      releaseMs = rig.ms - 1;
    }
  }
  assert(released);
  assert(rig.loop.machine().state() == LightState::Off);

  for (size_t i = 0; i < 60; i++) assert(commandAt(i) == RemoteFrame::Off);
  for (size_t i = 60; i < 120; i++) assert(commandAt(i) == RemoteFrame::On);

  size_t night = fake::count, confirm = fake::count;
  for (size_t i = 0; i < fake::count; i++) {
    const int c = commandAt(i);
    if (c == RemoteFrame::Nightlight && night == fake::count) night = i;
    if (c == RemoteFrame::Confirm && confirm == fake::count) confirm = i;
  }
  assert(night == 120);
  const uint32_t nightMs = fake::records[night].startUs / 1000;
  assert(nightMs >= releaseMs + 59900 && nightMs <= releaseMs + 60200);
  assert(confirm < fake::count);
  const uint32_t confirmMs = fake::records[confirm].startUs / 1000;
  assert(confirmMs >= releaseMs + 119900 && confirmMs <= releaseMs + 120200);
}

static void logCalled() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  rig.run(500);
  assert(logCount == 1);
  assert(logIs(0, "booting", "off", "SequenceDone"));

  rig.raw.jpPressed = true;
  rig.run(40);
  assert(logCount == 2);
  assert(logIs(1, "off", "jp", "JpPressed"));

  rig.raw.bypassExtended = true;  // Jp ignores this edge: no state change, no log
  rig.run(40);
  assert(logCount == 2);
  rig.raw.bypassExtended = false;
  rig.run(40);
  assert(logCount == 3);
  assert(logIs(2, "jp", "lockout", "BypassToNormal"));

  rig.run(3000);
  assert(logCount == 4);
  assert(logIs(3, "lockout", "lockout-wait", "SequenceDone"));
  rig.run(6000);
  assert(logCount == 5);
  assert(logIs(4, "lockout-wait", "off", "tick"));

  rig.loop.manual(RemoteFrame::Confirm, 5, rig.ms, rig.ms * 1000);
  assert(logCount == 6);
  assert(logIs(5, "off", "paused", "manual"));
  assert(logs[5].ms == rig.ms);
  rig.loop.manualCancel(rig.ms, rig.ms * 1000);  // already Paused: no change, no log
  assert(logCount == 6);
  rig.loop.resume();
  assert(logCount == 6);
  rig.pass();
  assert(logCount == 7);
  assert(logIs(6, "paused", "booting", "Resume"));
}

// The machine only asks for Start when the sequencer is idle, so no public path reaches a
// rejected start. The probe applies a Start output directly, and can fill the event queue.
struct ControlLoopProbe {
  static void apply(ControlLoop &loop, const LightOutput &out, uint32_t nowUs) { loop.apply(out, nowUs); }
  static bool push(ControlLoop &loop, LightEvent e) { return loop.events_.push(e); }
};

static void rejectedStartsCounted() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  assert(rig.loop.rejectedStarts() == 0);
  LightOutput out;
  memset(&out, 0, sizeof(out));
  out.kind = LightOutput::Start;
  out.sequence.steps[0].command = RemoteFrame::On;
  out.sequence.steps[0].repeats = 5;
  out.sequence.count = 1;

  rig.pass();  // boot Off is still sending
  assert(rig.loop.sequencer().state() == Sequencer::State::Sending);
  ControlLoopProbe::apply(rig.loop, out, rig.ms * 1000);
  assert(rig.loop.rejectedStarts() == 1);

  rig.runUntil(LightState::Off, 2000);
  assert(rig.loop.sequencer().state() == Sequencer::State::Idle);
  ControlLoopProbe::apply(rig.loop, out, rig.ms * 1000);
  assert(rig.loop.sequencer().state() == Sequencer::State::Sending);
  assert(rig.loop.rejectedStarts() == 1);
}

// The deadline uses the loop's own presence and debounced bypass level.
static void deadlineFromLoopInputs() {
  fake::clear();
  logCount = 0;
  Rig normal(RawInputs{false, false}, true);
  assert(normal.loop.msToDeadline(normal.ms) == 0);  // Booting has no deadline
  normal.runUntil(LightState::Bright, 5000);
  normal.run(100);
  const uint32_t last = normal.ms - 1;  // presence refreshed the idle clock on this pass
  assert(normal.loop.msToDeadline(last) == NormalDimMs);
  assert(normal.loop.msToDeadline(last + 1000) == NormalDimMs - 1000);

  fake::clear();
  logCount = 0;
  Rig extended(RawInputs{false, true}, true);
  extended.runUntil(LightState::Bright, 5000);
  extended.run(100);
  assert(extended.loop.msToDeadline(extended.ms - 1) == ExtendedDimMs);
}

static void remote_presence_lights_the_garage() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  rig.runUntil(LightState::Off, 2000);
  rig.run(500);
  assert(rig.loop.machine().state() == LightState::Off);
  const size_t before = fake::count;
  rig.loop.setRemotePresence(true);
  rig.pass();
  assert(rig.loop.machine().state() != LightState::Off);
  rig.loop.setRemotePresence(true);
  rig.run(200);
  assert(fake::count > before);
  assert(commandAt(before) == RemoteFrame::On);
}

// Variant 0 never calls setRemotePresence, 1 calls it with false every pass, 2 with true every pass.
// Presence is fed for the first 20 s only, so the lights come on, then dim and shut off.
static size_t runScript(int variant, LightState &finalState) {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, true);
  for (uint32_t i = 0; i < 300000; i++) {
    if (i == 20000) rig.feed = false;
    if (variant == 1) rig.loop.setRemotePresence(false);
    if (variant == 2) rig.loop.setRemotePresence(true);
    rig.pass();
  }
  finalState = rig.loop.machine().state();
  assert(fake::count <= fake::MaxRecords);
  return fake::count;
}

static void no_remote_matches_baseline() {
  static fake::Record baseline[fake::MaxRecords];
  LightState state;
  const size_t baselineCount = runScript(0, state);
  assert(state == LightState::Off);  // presence went absent and the lights shut down
  assert(baselineCount > 60);
  memcpy(baseline, fake::records, sizeof(fake::Record) * baselineCount);

  assert(runScript(1, state) == baselineCount);
  assert(state == LightState::Off);
  for (size_t i = 0; i < baselineCount; i++) assert(memcmp(&fake::records[i], &baseline[i], sizeof(fake::Record)) == 0);

  // Sensitivity: constant remote presence changes the recorded frames.
  const size_t remoteCount = runScript(2, state);
  assert(state != LightState::Off);
  bool differs = remoteCount != baselineCount;
  for (size_t i = 0; !differs && i < baselineCount; i++)
    differs = memcmp(&fake::records[i], &baseline[i], sizeof(fake::Record)) != 0;
  assert(differs);
}

// A rig in Off with the boot sequence finished, so a manual command starts from a quiet sequencer.
static void settleOff(Rig &rig) {
  rig.runUntil(LightState::Off, 2000);
  rig.run(100);
  assert(rig.loop.sequencer().state() == Sequencer::State::Idle);
}

static bool resumedAt(size_t from) {
  for (size_t i = from; i < logCount; i++)
    if (logIs(i, "paused", "booting", "Resume")) return true;
  return false;
}

static void link_pause_resumes_after_5_minutes() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  settleOff(rig);
  const uint32_t start = rig.ms;
  rig.loop.linkCommandSeen(start);
  rig.loop.manual(RemoteFrame::Confirm, 5, start, start * 1000, true);
  assert(rig.loop.machine().state() == LightState::Paused);
  const size_t logBefore = logCount;
  rig.run(ControlLoop::LinkPauseMs);  // passes at start .. start + 299999
  assert(rig.loop.machine().state() == LightState::Paused);
  assert(!resumedAt(logBefore));
  rig.pass();  // start + 300000
  assert(rig.loop.machine().state() == LightState::Booting);
  assert(logCount == logBefore + 1);  // the same transition `resume` makes
  assert(logIs(logBefore, "paused", "booting", "Resume"));
  // Fires once: booting finishes to Off and stays there.
  rig.run(10000);
  assert(rig.loop.machine().state() == LightState::Off);
}

static void link_pause_extended_by_link_command() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  settleOff(rig);
  const uint32_t start = rig.ms;
  rig.loop.manualCancel(start, start * 1000, true);
  assert(rig.loop.machine().state() == LightState::Paused);
  rig.run(200000);
  const uint32_t seen = rig.ms;
  rig.loop.linkCommandSeen(seen);  // e.g. `p status`: not a manual command, still extends the pause
  rig.run(ControlLoop::LinkPauseMs);  // passes at seen .. seen + 299999
  assert(rig.loop.machine().state() == LightState::Paused);
  rig.pass();
  assert(rig.loop.machine().state() == LightState::Booting);
  assert(logIs(logCount - 1, "paused", "booting", "Resume"));
}

// One pass per simulated second once the manual sequence has finished.
static void runSeconds(Rig &rig, uint32_t seconds) {
  for (uint32_t i = 0; i < seconds; i++) {
    rig.ms += 999;
    rig.pass();
  }
}

static void usb_pause_never_auto_resumes() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  settleOff(rig);
  rig.loop.linkCommandSeen(rig.ms);
  rig.loop.manual(RemoteFrame::Confirm, 5, rig.ms, rig.ms * 1000);
  rig.run(1000);  // the Confirm taps finish
  runSeconds(rig, 3600);
  assert(rig.loop.machine().state() == LightState::Paused);

  // The most recent manual command decides: a link pause followed by a USB one stays paused.
  rig.loop.manual(RemoteFrame::Confirm, 5, rig.ms, rig.ms * 1000, true);
  rig.run(1000);
  rig.loop.manual(RemoteFrame::Confirm, 5, rig.ms, rig.ms * 1000);
  rig.run(1000);
  runSeconds(rig, 3600);
  assert(rig.loop.machine().state() == LightState::Paused);
}

static void link_pause_across_rollover() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  settleOff(rig);
  rig.ms = 0xFFFFF000u;  // the clock is 4096 ms from wrapping
  rig.run(10);
  const uint32_t start = rig.ms;
  rig.loop.linkCommandSeen(start);
  rig.loop.manual(RemoteFrame::Confirm, 5, start, start * 1000, true);
  rig.run(ControlLoop::LinkPauseMs);  // crosses 0 about 4 s in
  assert(rig.ms < start);
  assert(rig.loop.machine().state() == LightState::Paused);
  rig.pass();
  assert(rig.loop.machine().state() == LightState::Booting);
  assert(logIs(logCount - 1, "paused", "booting", "Resume"));
  rig.runUntil(LightState::Off, 2000);
  // Paused again from USB much later: disarmed, so nothing fires.
  rig.loop.manual(RemoteFrame::Confirm, 5, rig.ms, rig.ms * 1000);
  rig.run(1000);
  runSeconds(rig, 600);
  assert(rig.loop.machine().state() == LightState::Paused);
}

// Every cause and state name the loop's log callback passes maps to a log-row code. Drives SequenceDone,
// JpPressed, BypassToNormal, tick, manual and Resume. BypassToExtended never changes the state, so the
// loop never logs it; its name is covered by log_rows_test's name_lookups_round_trip.
static void control_loop_causes_all_map() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  rig.run(500);
  rig.raw.jpPressed = true;
  rig.run(40);
  rig.raw.bypassExtended = true;
  rig.run(40);
  rig.raw.bypassExtended = false;
  rig.run(9040);
  rig.loop.manual(RemoteFrame::Confirm, 5, rig.ms, rig.ms * 1000);
  rig.loop.resume();
  rig.pass();
  const char *const wanted[6] = {"SequenceDone", "JpPressed", "BypassToNormal", "tick", "manual", "Resume"};
  bool seen[6] = {false, false, false, false, false, false};
  for (size_t i = 0; i < logCount; i++) {
    uint8_t code, from, to;
    assert(LogRows::causeCode(logs[i].cause, code));
    assert(LogRows::lightStateCode(logs[i].from, from) && LogRows::lightStateCode(logs[i].to, to));
    for (int k = 0; k < 6; k++)
      if (!strcmp(logs[i].cause, wanted[k])) seen[k] = true;
  }
  for (int k = 0; k < 6; k++) assert(seen[k]);
  for (uint8_t s = 0; s < static_cast<uint8_t>(LightState::Count); s++) {
    uint8_t back;
    assert(LogRows::lightStateCode(lightStateName(static_cast<LightState>(s)), back) && back == s);
  }
}

// Remote presence counts only while the flag says so: once it is false the idle clock runs.
static void remote_presence_follows_the_flag() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  rig.runUntil(LightState::Off, 2000);
  rig.run(500);
  for (int i = 0; i < 5000 && rig.loop.machine().state() != LightState::Bright; i++) {
    rig.loop.setRemotePresence(true);
    rig.pass();
  }
  assert(rig.loop.machine().state() == LightState::Bright);
  rig.loop.setRemotePresence(true);
  rig.pass();
  const uint32_t last = rig.ms - 1;
  assert(rig.loop.msToDeadline(last) == NormalDimMs);  // refreshed by remote presence
  for (int i = 0; i < 1000; i++) {
    rig.loop.setRemotePresence(false);
    rig.pass();
  }
  assert(rig.loop.msToDeadline(rig.ms - 1) == NormalDimMs - (rig.ms - 1 - last));
}

// A manual command from the link starts the 5 minutes itself, without a linkCommandSeen call.
static void link_manual_starts_the_pause_clock() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  settleOff(rig);
  rig.run(20000);
  const uint32_t start = rig.ms;
  rig.loop.manual(RemoteFrame::Confirm, 5, start, start * 1000, true);
  assert(rig.loop.machine().state() == LightState::Paused);
  rig.run(ControlLoop::LinkPauseMs);  // passes at start .. start + 299999
  assert(rig.loop.machine().state() == LightState::Paused);
  rig.pass();
  assert(rig.loop.machine().state() == LightState::Booting);
}

// When the queue is full at the five-minute mark, the Resume is raised on a later pass.
static void full_queue_keeps_auto_resume_armed() {
  fake::clear();
  logCount = 0;
  Rig rig(RawInputs{false, false}, false);
  settleOff(rig);
  const uint32_t start = rig.ms;
  rig.loop.linkCommandSeen(start);
  rig.loop.manual(RemoteFrame::Confirm, 5, start, start * 1000, true);
  rig.run(ControlLoop::LinkPauseMs);
  assert(rig.loop.machine().state() == LightState::Paused);
  // Fill the queue with events Paused ignores, so the Resume cannot be queued on the next pass.
  for (int i = 0; i < EventQueue::Capacity; i++) assert(ControlLoopProbe::push(rig.loop, LightEvent::BypassToExtended));
  assert(!ControlLoopProbe::push(rig.loop, LightEvent::BypassToExtended));
  assert(rig.loop.events().dropped() == 1);
  rig.pass();
  assert(rig.loop.machine().state() == LightState::Paused);
  // The armed resume checked for room instead of pushing into the full queue: nothing more dropped.
  assert(rig.loop.events().dropped() == 1);
  rig.run(20);
  assert(rig.loop.machine().state() == LightState::Booting);
  assert(logIs(logCount - 1, "paused", "booting", "Resume"));
}

int main() {
  bootInNormalNoShutdown();
  deadlineFromLoopInputs();
  rejectedStartsCounted();
  doneBeforeInput();
  bypassBeforeJp();
  oneEventPerPass();
  endToEnd();
  logCalled();
  remote_presence_lights_the_garage();
  no_remote_matches_baseline();
  link_pause_resumes_after_5_minutes();
  link_pause_extended_by_link_command();
  usb_pause_never_auto_resumes();
  link_pause_across_rollover();
  control_loop_causes_all_map();
  remote_presence_follows_the_flag();
  link_manual_starts_the_pause_clock();
  full_queue_keeps_auto_resume_armed();
  printf("control_loop ok\n");
  return 0;
}
