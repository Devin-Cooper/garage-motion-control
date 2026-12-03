#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../sequencer.h"

#include "fake_radio.h"

static Sequence seqOf(uint8_t n, Step a, Step b = Step{0, 0, 0}, Step c = Step{0, 0, 0}) {
  Sequence s;
  s.steps[0] = a;
  s.steps[1] = b;
  s.steps[2] = c;
  s.count = n;
  return s;
}

// Polls every stepUs until maxPolls; returns how many times poll returned true.
static int run(Sequencer &q, uint32_t &now, uint32_t stepUs, uint32_t maxPolls) {
  int trues = 0;
  for (uint32_t i = 0; i < maxPolls; i++) {
    fake::nowUs = now;
    if (q.poll(now)) trues++;
    now += stepUs;
    if (q.state() == Sequencer::State::Idle && !q.frameInFlight()) break;
  }
  return trues;
}

static void checkSpacing(size_t from, size_t to) {
  for (size_t i = from + 1; i < to; i++)
    assert(fake::records[i].startUs - fake::records[i - 1].startUs >= Sequencer::FrameIntervalUs);
}

static bool headIs(size_t i, uint8_t command, uint8_t counter) {
  uint8_t b[RemoteFrame::BodyBytes];
  RemoteFrame::body(command, 0, counter, b);
  uint32_t h = 2166136261u;
  for (size_t k = 0; k < RemoteFrame::BodyBytes; k++) h = (h ^ b[k]) * 16777619u;
  return h == fake::records[i].hash && memcmp(b, fake::records[i].head, 8) == 0;
}

static void singleTap() {
  fake::clear();
  Sequencer q(fake::port());
  uint32_t now = 100;
  assert(q.start(seqOf(1, Step{RemoteFrame::On, 60, 0}), now));
  assert(q.step() == 0);
  int trues = run(q, now, 500, 100000);
  assert(trues == 1);
  assert(fake::count == 60);
  checkSpacing(0, fake::count);
  assert(q.state() == Sequencer::State::Idle);
  assert(q.counter() == 1);
  assert(q.faults() == 0);
  assert(!q.poll(now + 100000));
}

static void threeStepsAndGaps() {
  fake::clear();
  Sequencer q(fake::port());
  uint32_t now = 0;
  assert(q.start(seqOf(2, Step{RemoteFrame::Nightlight, 60, 300}, Step{RemoteFrame::TemperatureDown, 1280, 0}), now));
  int trues = run(q, now, 500, 1000000);
  assert(trues == 1);
  assert(fake::count == 1340);
  checkSpacing(0, fake::count);
  assert(fake::records[60].startUs - fake::records[59].doneUs >= 300000);
  assert(headIs(0, RemoteFrame::Nightlight, 0));
  assert(headIs(59, RemoteFrame::Nightlight, 0));
  assert(headIs(60, RemoteFrame::TemperatureDown, 1));
  assert(headIs(1339, RemoteFrame::TemperatureDown, 1));
  assert(fake::records[0].hash != fake::records[60].hash);
  assert(q.counter() == 2);
}

static void startRefusedWhenBusy() {
  fake::clear();
  Sequencer q(fake::port());
  uint32_t now = 0;
  assert(q.start(seqOf(2, Step{RemoteFrame::On, 5, 50}, Step{RemoteFrame::Off, 5, 0}), now));
  int trues = 0;
  bool sawGap = false;
  for (int i = 0; i < 100000; i++) {
    fake::nowUs = now;
    if (q.poll(now)) trues++;
    if (q.state() == Sequencer::State::Sending || q.state() == Sequencer::State::Gap) {
      sawGap = sawGap || q.state() == Sequencer::State::Gap;
      assert(!q.start(seqOf(1, Step{RemoteFrame::Cycle, 3, 0}), now));
    }
    now += 500;
    if (q.state() == Sequencer::State::Idle) break;
  }
  assert(sawGap);
  assert(trues == 1);
  assert(fake::count == 10);
  for (size_t i = 0; i < 5; i++) assert(headIs(i, RemoteFrame::On, 0));
  for (size_t i = 5; i < 10; i++) assert(headIs(i, RemoteFrame::Off, 1));
  assert(q.counter() == 2);
}

static void replaceMidStep() {
  fake::clear();
  Sequencer q(fake::port());
  uint32_t now = 0;
  assert(q.start(seqOf(1, Step{RemoteFrame::On, 60, 0}), now));
  int trues = 0;
  while (fake::count < 10) {
    fake::nowUs = now;
    if (q.poll(now)) trues++;
    now += 500;
  }
  assert(q.frameInFlight());
  q.replace(seqOf(1, Step{RemoteFrame::Off, 60, 0}), now);
  assert(q.frameInFlight());
  trues += run(q, now, 500, 100000);
  assert(trues == 1);
  assert(fake::count == 70);
  checkSpacing(0, fake::count);
  for (size_t i = 0; i < 10; i++) assert(headIs(i, RemoteFrame::On, 0));
  for (size_t i = 10; i < 70; i++) assert(headIs(i, RemoteFrame::Off, 1));
  assert(q.counter() == 2);

  // Replace when idle behaves like start.
  fake::clear();
  Sequencer r(fake::port());
  now = 0;
  r.replace(seqOf(1, Step{RemoteFrame::Off, 4, 0}), now);
  assert(run(r, now, 500, 100000) == 1);
  assert(fake::count == 4);
}

static void replaceDuringGap() {
  fake::clear();
  Sequencer q(fake::port());
  uint32_t now = 0;
  assert(q.start(seqOf(2, Step{RemoteFrame::On, 3, 100}, Step{RemoteFrame::Off, 3, 0}), now));
  while (q.state() != Sequencer::State::Gap) {
    fake::nowUs = now;
    q.poll(now);
    now += 500;
  }
  q.replace(seqOf(1, Step{RemoteFrame::Cycle, 2, 0}), now);
  assert(q.state() == Sequencer::State::Sending);
  assert(run(q, now, 500, 100000) == 1);
  assert(fake::count == 5);
  assert(headIs(3, RemoteFrame::Cycle, 1));
}

static void cancelReportsNothing() {
  fake::clear();
  Sequencer q(fake::port());
  uint32_t now = 0;
  assert(q.start(seqOf(1, Step{RemoteFrame::On, 60, 0}), now));
  while (fake::count < 5) {
    fake::nowUs = now;
    q.poll(now);
    now += 500;
  }
  assert(q.frameInFlight());
  q.cancel();
  assert(q.frameInFlight());
  const size_t atCancel = fake::count;
  int trues = 0;
  for (int i = 0; i < 20000; i++) {
    fake::nowUs = now;
    if (q.poll(now)) trues++;
    now += 500;
  }
  assert(trues == 0);
  assert(fake::count == atCancel);
  assert(q.state() == Sequencer::State::Idle);
  assert(!q.frameInFlight());

  // Cancel during a gap takes effect at once.
  fake::clear();
  Sequencer g(fake::port());
  now = 0;
  assert(g.start(seqOf(2, Step{RemoteFrame::On, 2, 1000}, Step{RemoteFrame::Off, 2, 0}), now));
  while (g.state() != Sequencer::State::Gap) {
    fake::nowUs = now;
    g.poll(now);
    now += 500;
  }
  g.cancel();
  assert(g.state() == Sequencer::State::Idle);
  trues = 0;
  for (int i = 0; i < 5000; i++) {
    fake::nowUs = now;
    if (g.poll(now)) trues++;
    now += 500;
  }
  assert(trues == 0);
  assert(fake::count == 2);
}

static void watchdog() {
  fake::clear();
  Sequencer q(fake::port());
  uint32_t now = 1000;
  fake::stuckNext = true;
  assert(q.start(seqOf(1, Step{RemoteFrame::On, 5, 0}), now));
  const uint32_t first = now;
  int trues = run(q, now, 500, 100000);
  assert(trues == 1);
  assert(fake::resets == 1);
  assert(fake::lastResetUs - first >= Sequencer::WatchdogUs);
  assert(fake::lastResetUs - first < Sequencer::WatchdogUs + 1000);
  assert(q.faults() == 1);
  assert(fake::count == 5);
}

static void microsRolloverMidHold() {
  fake::clear();
  Sequencer q(fake::port());
  uint32_t now = 0xFFFFFFFFu - 2000000u;
  assert(q.start(seqOf(1, Step{RemoteFrame::TemperatureDown, 1280, 0}), now));
  const uint32_t begin = now;
  int trues = run(q, now, 500, 100000);
  assert(now < begin);  // the timestamp wrapped during the hold
  assert(trues == 1);
  assert(fake::count == 1280);
  checkSpacing(0, fake::count);
  assert(q.faults() == 0);
}

int main() {
  singleTap();
  threeStepsAndGaps();
  startRefusedWhenBusy();
  replaceMidStep();
  replaceDuringGap();
  cancelReportsNothing();
  watchdog();
  microsRolloverMidHold();
  printf("sequencer ok\n");
  return 0;
}
