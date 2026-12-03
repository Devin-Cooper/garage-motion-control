#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../radio_owner.h"
#include "../sequencer.h"

#include "fake_hw.h"

typedef RadioOwner::State S;

static uint8_t lightBody[RemoteFrame::BodyBytes];

// One owner on the fake hardware, polled every stepUs (100 us unless a test changes it).
// Calls the test makes after poll() happen at the time of that poll, as they would later in
// the same loop pass.
struct Rig {
  RadioOwner o;
  uint32_t now;
  uint32_t stepUs;
  explicit Rig(bool lightRole) : o(fakehw::hw(), lightRole), now(1000), stepUs(100) {}
  void poll(bool idle = true) {
    now += stepUs;
    fakehw::now = now;
    o.poll(now, idle);
  }
};

static void toListening(Rig &r) {
  r.o.listen(true);
  for (int i = 0; i < 10 && r.o.state() != S::Listening; i++) r.poll();
  assert(r.o.state() == S::Listening);
}

// Puts one packet on the air and polls until the owner has it.
static void receive(Rig &r, uint8_t first, bool crc) {
  uint8_t p[20];
  for (size_t i = 0; i < sizeof(p); i++) p[i] = static_cast<uint8_t>(first + i);
  fakehw::inject(p, sizeof(p), crc, -40);
  for (int i = 0; i < 20 && r.o.state() == S::Listening; i++) r.poll();
  assert(r.o.state() == S::LinkIdle);
}

static bool takeFirst(Rig &r, uint8_t first) {
  const uint8_t *payload = nullptr;
  uint8_t length = 0;
  int8_t rssi = 0;
  if (!r.o.take(payload, length, rssi)) return false;
  assert(length == 20 && payload[0] == first && payload[19] == static_cast<uint8_t>(first + 19));
  assert(rssi == -40);
  return true;
}

static bool takeAny(Rig &r) {
  const uint8_t *payload = nullptr;
  uint8_t length = 0;
  int8_t rssi = 0;
  return r.o.take(payload, length, rssi);
}

// Plays the sequencer's part for one frame: polls (sequencer busy) and asks frameDone()
// each pass. Returns the index of the light transmit in the log.
static size_t runFrame(Rig &r, size_t mark) {
  for (int i = 0; i < 200; i++) {
    r.poll(false);
    if (r.o.frameDone()) {
      const size_t tx = fakehw::findLightTx(mark);
      assert(tx < fakehw::callCount);
      return tx;
    }
  }
  assert(false);
  return 0;
}

// ---- Today's driver (radio_nrf.cpp) expressed over the same fake hardware ----
namespace today {
static bool started;
static const uint8_t *pendingBody;
static bool restarting;
static uint32_t restarts;
static void begin() {
  started = false;
  pendingBody = nullptr;
  restarting = false;
  restarts = 0;
  fakehw::loadLight();
}
static void beginFrame(const uint8_t *body) {
  started = true;
  if (fakehw::crystalRunning()) {
    restarting = false;
    fakehw::startTx(body);
    return;
  }
  fakehw::startCrystal();
  if (!restarting) {
    restarting = true;
    restarts++;
  }
  pendingBody = body;
}
static bool frameDone() {
  if (pendingBody) {
    if (!fakehw::crystalRunning()) {
      if (fakehw::clockStopped()) fakehw::startCrystal();
      return false;
    }
    restarting = false;
    fakehw::startTx(pendingBody);
    pendingBody = nullptr;
    return false;
  }
  return !started || fakehw::disabled();
}
static void reset() {
  fakehw::powerReset();
  fakehw::loadLight();
  started = false;
  pendingBody = nullptr;
  restarting = false;
}
static RadioPort port() {
  RadioPort p;
  p.beginFrame = beginFrame;
  p.frameDone = frameDone;
  p.reset = reset;
  return p;
}
}  // namespace today

// ---- The owner wrapped as a RadioPort, the way the role file will wrap it ----
static RadioOwner *owner;
static void ownerBegin(const uint8_t *body) { owner->beginFrame(body); }
static bool ownerDone() { return owner->frameDone(); }
static void ownerReset() { owner->resetLight(); }
static RadioPort ownerPort() {
  RadioPort p;
  p.beginFrame = ownerBegin;
  p.frameDone = ownerDone;
  p.reset = ownerReset;
  return p;
}

static Sequence seqOf(uint8_t n, Step a, Step b = Step{0, 0, 0}) {
  Sequence s;
  memset(&s, 0, sizeof(s));
  s.steps[0] = a;
  s.steps[1] = b;
  s.count = n;
  return s;
}

static fakehw::Call savedCalls[fakehw::MaxCalls];

// Runs the sequencer against today's driver or the owner through crystal outages and a
// stuck frame. Variant 0: one short outage. Variant 1: a stuck frame, an outage longer
// than the watchdog, and a crystal start that USB cancels. Returns the restart count.
static uint32_t lightScenario(bool useOwner, int variant) {
  fakehw::clear();
  RadioOwner o(fakehw::hw(), true);
  assert(fakehw::callCount == 0);  // the constructor never touches the hardware
  owner = &o;
  Sequencer q(useOwner ? ownerPort() : today::port());
  uint32_t now = 1000;
  for (int pass = 0; pass < 6000; pass++) {
    fakehw::now = now;
    if (useOwner) {
      o.poll(now, q.state() == Sequencer::State::Idle && !q.frameInFlight());
    } else if (pass == 0) {
      today::begin();
    }
    if (now == 10000) assert(q.start(seqOf(2, Step{RemoteFrame::On, 60, 40}, Step{RemoteFrame::Off, 60, 0}), now));
    if (variant == 0) {
      if (now == 50000) fakehw::stopCrystal();
    } else {
      fakehw::xtalStartDelayUs = 25000;
      if (now == 30000) fakehw::stuck = true;
      if (now == 100000) fakehw::stopCrystal();
      if (now == 300000) fakehw::stopCrystal();
      if (now == 300500) fakehw::stopCrystal();  // USB cancels the start
    }
    q.poll(now);
    now += 100;
  }
  assert(q.state() == Sequencer::State::Idle);
  if (variant == 1) assert(q.faults() >= 2);
  return useOwner ? o.hfclkRestarts() : today::restarts;
}

static void light_only_matches_today() {
  for (int variant = 0; variant < 2; variant++) {
    const uint32_t todayRestarts = lightScenario(false, variant);
    const size_t todayCount = fakehw::callCount;
    memcpy(savedCalls, fakehw::calls, todayCount * sizeof(fakehw::Call));
    const uint32_t ownerRestarts = lightScenario(true, variant);
    assert(fakehw::callCount == todayCount);
    for (size_t i = 0; i < todayCount; i++) {
      assert(fakehw::calls[i].fn == savedCalls[i].fn);
      assert(fakehw::calls[i].us == savedCalls[i].us);
      assert(fakehw::calls[i].config == savedCalls[i].config);
      assert(fakehw::calls[i].hasBuffer == savedCalls[i].hasBuffer);
      assert(fakehw::calls[i].hash == savedCalls[i].hash);
    }
    assert(ownerRestarts == todayRestarts);
    assert(fakehw::countFrom(0, fakehw::LoadLink) == 0);
    assert(fakehw::countFrom(0, fakehw::StartRx) == 0);
    assert(fakehw::countFrom(0, fakehw::Disable) == 0);
    assert(fakehw::txWithoutCrystal == 0);
    assert(fakehw::lightTxEnds >= 100);
    if (variant == 0) {
      assert(ownerRestarts == 1);
      assert(fakehw::countFrom(0, fakehw::LoadLight) == 1);
      assert(fakehw::countFrom(0, fakehw::StartCrystal) >= 1);
      assert(fakehw::countFrom(0, fakehw::PowerReset) == 0);
    } else {
      assert(ownerRestarts >= 2);
      assert(fakehw::countFrom(0, fakehw::PowerReset) >= 2);
    }
  }
}

static void frame_preempts_listening() {
  fakehw::clear();
  fakehw::disableDelayUs = 300;
  RemoteFrame::body(RemoteFrame::On, 0, 0, lightBody);
  Rig r(true);
  toListening(r);
  const size_t mark = fakehw::callCount;
  const uint32_t asked = r.now;
  r.o.beginFrame(lightBody);
  assert(r.o.state() == S::ToLight);
  const size_t dis = fakehw::findFrom(mark, fakehw::Disable);
  assert(dis < fakehw::callCount && fakehw::calls[dis].us == asked);
  const size_t tx = runFrame(r, mark);
  assert(fakehw::calls[tx].us - asked <= RadioOwner::SwitchBoundUs);
  assert(fakehw::calls[tx].hash == fakehw::fnv(lightBody, RemoteFrame::BodyBytes));
  assert(fakehw::findFrom(mark, fakehw::LoadLight) < tx);
  assert(r.o.maxSwitchUs() == fakehw::calls[tx].us - asked);
  assert(r.o.maxSwitchUs() > 0);
  assert(r.o.state() == S::Light);
  assert(r.o.linkFaults() == 0);
  // Later frames of the sequence go straight out and do not count as switches.
  const uint32_t firstSwitch = r.o.maxSwitchUs();
  for (int i = 0; i < 40; i++) r.poll(false);
  const size_t mark2 = fakehw::callCount;
  r.o.beginFrame(lightBody);
  assert(fakehw::findLightTx(mark2) < fakehw::callCount);
  runFrame(r, mark2);
  assert(r.o.maxSwitchUs() == firstSwitch);
}

static void frame_preempts_answering() {
  fakehw::clear();
  RemoteFrame::body(RemoteFrame::On, 0, 0, lightBody);
  Rig r(true);
  toListening(r);
  receive(r, 10, true);
  assert(takeFirst(r, 10));
  const uint8_t answer[40] = {1, 2, 3};
  assert(r.o.send(answer, sizeof(answer)));
  assert(r.o.state() == S::Answering);
  r.poll();
  r.poll();
  r.poll();
  assert(r.o.state() == S::Answering);
  const size_t mark = fakehw::callCount;
  const uint32_t asked = r.now;
  r.o.beginFrame(lightBody);
  const size_t dis = fakehw::findFrom(mark, fakehw::Disable);
  assert(dis < fakehw::callCount && fakehw::calls[dis].us == asked);  // half-sent answer cut
  assert(!r.o.sendDone());
  for (int i = 0; i < 200; i++) {
    r.poll(false);
    assert(!r.o.sendDone());
    if (r.o.frameDone()) break;
  }
  const size_t tx = fakehw::findLightTx(mark);
  assert(tx < fakehw::callCount);
  assert(fakehw::calls[tx].us - asked <= RadioOwner::SwitchBoundUs);
  assert(fakehw::lightTxEnds == 1);
  for (int i = 0; i < 20; i++) {
    r.poll();
    assert(!r.o.sendDone());
  }
  assert(r.o.state() == S::LinkIdle);  // back on the link, not listening while held
  assert(fakehw::linkTxEnds == 0);
  assert(!takeAny(r));  // handed out once only
  r.o.release();
  r.poll();
  assert(r.o.state() == S::Listening);
  assert(!r.o.sendDone());
}

static void frame_during_switch() {
  RemoteFrame::body(RemoteFrame::On, 0, 0, lightBody);
  // (a) In ToLink right after leaving the light configuration.
  {
    fakehw::clear();
    Rig r(true);
    r.o.listen(true);
    r.poll();
    assert(r.o.state() == S::ToLink);
    const size_t mark = fakehw::callCount;
    const uint32_t asked = r.now;
    r.o.beginFrame(lightBody);
    const size_t tx = runFrame(r, mark);
    assert(fakehw::calls[tx].us - asked <= RadioOwner::SwitchBoundUs);
    assert(fakehw::countFrom(0, fakehw::LoadLink) == 0);
  }
  // (b) In ToLink while a reception is being stopped slowly.
  {
    fakehw::clear();
    fakehw::disableDelayUs = 700;
    Rig r(true);
    toListening(r);
    r.o.listen(false);
    r.poll();
    assert(r.o.state() == S::ToLink);
    r.poll();
    assert(r.o.state() == S::ToLink);
    r.o.listen(true);
    const size_t mark = fakehw::callCount;
    const uint32_t asked = r.now;
    r.o.beginFrame(lightBody);
    assert(r.o.state() == S::ToLight);
    const size_t tx = runFrame(r, mark);
    assert(fakehw::calls[tx].us - asked <= RadioOwner::SwitchBoundUs);
    assert(r.o.linkFaults() == 0);
  }
  // (c) In ToLight, already leaving the link because the sequencer went busy.
  {
    fakehw::clear();
    fakehw::disableDelayUs = 700;
    Rig r(true);
    toListening(r);
    r.poll(false);
    assert(r.o.state() == S::ToLight);
    const size_t mark = fakehw::callCount;
    const uint32_t asked = r.now;
    r.o.beginFrame(lightBody);
    const size_t tx = runFrame(r, mark);
    assert(fakehw::calls[tx].us - asked <= RadioOwner::SwitchBoundUs);
    assert(r.o.maxSwitchUs() == fakehw::calls[tx].us - asked);
  }
  // (d) A disable that never completes: reset early and send within the bound, even with a
  // long loop pass.
  {
    fakehw::clear();
    Rig r(true);
    toListening(r);
    r.stepUs = 400;
    fakehw::stuck = true;
    const size_t mark = fakehw::callCount;
    const uint32_t asked = r.now;
    r.o.beginFrame(lightBody);
    const size_t tx = runFrame(r, mark);
    const size_t reset = fakehw::findFrom(mark, fakehw::PowerReset);
    assert(reset < tx);
    assert(fakehw::calls[reset].us - asked >= RadioOwner::SwitchResetUs);
    assert(fakehw::calls[reset].us - asked < RadioOwner::SwitchBoundUs);
    assert(fakehw::calls[tx].us - asked <= RadioOwner::SwitchBoundUs);
    assert(r.o.linkFaults() == 1);
    assert(r.o.maxSwitchUs() <= RadioOwner::SwitchBoundUs);
  }
}

static void deaf_for_whole_sequence() {
  fakehw::clear();
  Rig r(true);
  owner = &r.o;
  Sequencer q(ownerPort());
  toListening(r);
  const uint8_t junk[8] = {9, 9, 9};
  const size_t rxBefore = fakehw::rxEnds;
  size_t mark = 0;
  bool begun = false;
  uint32_t idleAgainUs = 0;
  for (int pass = 0; pass < 2000; pass++) {
    const bool idle = q.state() == Sequencer::State::Idle && !q.frameInFlight();
    r.poll(idle);
    if (begun && idle) {
      idleAgainUs = r.now;
      break;
    }
    if (begun) {
      if (fakehw::findLightTx(mark) < fakehw::callCount) {
        assert(fakehw::config == fakehw::Light);
        assert(r.o.state() == S::Light);
      }
      if (pass % 50 == 0) fakehw::inject(junk, sizeof(junk), true, -30);
      assert(!takeAny(r));
    }
    if (!begun) {
      mark = fakehw::callCount;
      assert(q.start(seqOf(2, Step{RemoteFrame::On, 3, 30}, Step{RemoteFrame::Off, 3, 0}), r.now));
      begun = true;
    }
    q.poll(r.now);
  }
  assert(idleAgainUs != 0);
  assert(fakehw::countFrom(mark, fakehw::StartRx) == 0);
  assert(fakehw::countFrom(mark, fakehw::LoadLink) == 0);
  assert(fakehw::rxEnds == rxBefore);
  assert(fakehw::lightTxEnds == 6);
  assert(r.o.state() == S::ToLink);
  fakehw::packetWaiting = false;
  r.poll();
  const size_t link = fakehw::findFrom(mark, fakehw::LoadLink);
  const size_t rx = fakehw::findFrom(mark, fakehw::StartRx);
  assert(link < rx && rx < fakehw::callCount);
  assert(fakehw::calls[link].us == idleAgainUs + 100 && fakehw::calls[rx].us == idleAgainUs + 100);
  assert(r.o.state() == S::Listening);
  receive(r, 30, true);
  assert(takeFirst(r, 30));
}

static void held_packet_not_overwritten() {
  fakehw::clear();
  Rig r(true);
  toListening(r);
  receive(r, 10, true);
  assert(takeFirst(r, 10));
  const size_t mark = fakehw::callCount;
  uint8_t second[20];
  for (size_t i = 0; i < sizeof(second); i++) second[i] = static_cast<uint8_t>(50 + i);
  fakehw::inject(second, sizeof(second), true, -40);
  for (int i = 0; i < 100; i++) {
    r.poll();
    assert(!takeAny(r));
  }
  assert(fakehw::countFrom(mark, fakehw::StartRx) == 0);
  r.o.release();
  r.poll();
  assert(fakehw::countFrom(mark, fakehw::StartRx) == 1);
  receive(r, 50, true);
  assert(takeFirst(r, 50));
}

static void held_packet_survives_preemption() {
  RemoteFrame::body(RemoteFrame::On, 0, 0, lightBody);
  fakehw::clear();
  Rig r(true);
  owner = &r.o;
  Sequencer q(ownerPort());
  toListening(r);
  receive(r, 10, true);
  const uint8_t *payload = nullptr;
  uint8_t length = 0;
  int8_t rssi = 0;
  assert(r.o.take(payload, length, rssi));
  uint8_t copy[20];
  assert(length == sizeof(copy));
  memcpy(copy, payload, sizeof(copy));
  const size_t mark = fakehw::callCount;
  // Light work arrives while the packet is held, and another packet is on the air.
  uint8_t other[20];
  memset(other, 0xEE, sizeof(other));
  fakehw::inject(other, sizeof(other), true, -20);
  assert(q.start(seqOf(2, Step{RemoteFrame::On, 3, 20}, Step{RemoteFrame::Off, 3, 0}), r.now));
  q.poll(r.now);
  int idlePasses = 0;
  for (int pass = 0; pass < 2000 && idlePasses < 50; pass++) {
    const bool idle = q.state() == Sequencer::State::Idle && !q.frameInFlight();
    r.poll(idle);
    q.poll(r.now);
    if (idle) idlePasses++;
  }
  assert(idlePasses == 50);
  assert(fakehw::lightTxEnds == 6);
  assert(fakehw::countFrom(mark, fakehw::LoadLink) == 1);  // back on the link configuration
  assert(fakehw::countFrom(mark, fakehw::StartRx) == 0);   // but not listening
  assert(r.o.state() == S::LinkIdle);
  assert(memcmp(payload, copy, sizeof(copy)) == 0);
  assert(!takeAny(r));
  r.o.release();
  r.poll();
  assert(fakehw::countFrom(mark, fakehw::StartRx) == 1);
  assert(r.o.state() == S::Listening);
  // The packet that was on the air arrives now.
  for (int i = 0; i < 20 && r.o.state() == S::Listening; i++) r.poll();
  assert(r.o.state() == S::LinkIdle);
  const uint8_t *next = nullptr;
  assert(r.o.take(next, length, rssi));
  assert(length == 20 && next[0] == 0xEE && rssi == -20);
}

static void rearm_after_every_outcome() {
  RemoteFrame::body(RemoteFrame::On, 0, 0, lightBody);
  fakehw::clear();
  Rig r(true);
  toListening(r);
  // Accepted, then released.
  receive(r, 10, true);
  assert(takeFirst(r, 10));
  r.o.release();
  size_t mark = fakehw::callCount;
  r.poll();
  assert(fakehw::countFrom(mark, fakehw::StartRx) == 1 && r.o.state() == S::Listening);
  // Rejected by the hardware CRC.
  receive(r, 20, false);
  assert(!takeAny(r));
  assert(r.o.crcRejects() == 1);
  mark = fakehw::callCount;
  r.poll();
  assert(fakehw::countFrom(mark, fakehw::StartRx) == 1 && r.o.state() == S::Listening);
  // Held, then aborted for light work.
  receive(r, 30, true);
  assert(takeFirst(r, 30));
  mark = fakehw::callCount;
  r.o.beginFrame(lightBody);
  runFrame(r, mark);
  for (int i = 0; i < 5; i++) r.poll();
  assert(r.o.state() == S::LinkIdle);
  assert(fakehw::countFrom(mark, fakehw::StartRx) == 0);  // still held
  assert(!takeAny(r));
  r.o.release();
  r.poll();
  assert(r.o.state() == S::Listening);
  assert(fakehw::countFrom(mark, fakehw::StartRx) == 1);
  receive(r, 40, true);
  assert(takeFirst(r, 40));
  assert(r.o.crcRejects() == 1);
}

static void completion_is_per_operation() {
  RemoteFrame::body(RemoteFrame::On, 0, 0, lightBody);
  // A link answer that ends just as a frame begins does not complete the frame.
  fakehw::clear();
  fakehw::txDelayUs = 300;
  Rig r(true);
  toListening(r);
  receive(r, 10, true);
  assert(takeFirst(r, 10));
  const uint8_t answer[30] = {7};
  assert(r.o.send(answer, sizeof(answer)));
  r.poll();
  r.poll();
  assert(r.o.state() == S::Answering);
  fakehw::now = r.now + 100;  // the answer ends on air before the owner looks
  const size_t mark = fakehw::callCount;
  r.o.beginFrame(lightBody);
  fakehw::txDelayUs = 1700;
  assert(fakehw::linkTxEnds == 1);
  assert(!r.o.frameDone());
  for (int i = 0; i < 200; i++) {
    r.poll(false);
    const bool done = r.o.frameDone();
    assert(done == (fakehw::lightTxEnds == 1));
    assert(!r.o.sendDone());
    if (done) break;
  }
  assert(fakehw::lightTxEnds == 1);
  assert(fakehw::findLightTx(mark) < fakehw::callCount);
  // A light frame end does not complete the next answer.
  r.o.release();
  for (int i = 0; i < 5; i++) r.poll();
  assert(!r.o.sendDone());
  receive(r, 20, true);
  assert(takeFirst(r, 20));
  assert(r.o.send(answer, sizeof(answer)));
  for (int i = 0; i < 40; i++) {
    r.poll();
    assert(r.o.sendDone() == (fakehw::linkTxEnds == 2));
  }
  assert(r.o.sendDone());
  assert(fakehw::lightTxEnds == 1);
  assert(fakehw::lastLinkTx[0] == sizeof(answer) && fakehw::lastLinkTx[1] == 7);

  // A link answer that ended, then a frame held for the crystal: the radio sits disabled,
  // but the frame is not done until it has been sent and has ended.
  fakehw::clear();
  fakehw::txDelayUs = 300;
  fakehw::xtalStartDelayUs = 1500;
  Rig c(true);
  toListening(c);
  receive(c, 10, true);
  assert(takeFirst(c, 10));
  assert(c.o.send(answer, sizeof(answer)));
  c.poll();
  c.poll();
  fakehw::now = c.now + 100;
  fakehw::stopCrystal();
  const size_t mark2 = fakehw::callCount;
  c.o.beginFrame(lightBody);
  fakehw::txDelayUs = 1700;
  assert(fakehw::linkTxEnds == 1);
  for (int i = 0; i < 200; i++) {
    const bool done = c.o.frameDone();
    assert(done == (fakehw::lightTxEnds == 1));
    if (done) break;
    c.poll(false);
  }
  assert(fakehw::lightTxEnds == 1);
  assert(fakehw::txWithoutCrystal == 0);
  assert(fakehw::findLightTx(mark2) < fakehw::callCount);
  assert(c.o.hfclkRestarts() == 1);
}

static void crystal_stops_while_listening() {
  fakehw::clear();
  fakehw::xtalStartDelayUs = 800;
  Rig r(true);
  toListening(r);
  const size_t mark = fakehw::callCount;
  fakehw::stopCrystal();
  r.poll();
  const uint32_t seen = r.now;
  const size_t dis = fakehw::findFrom(mark, fakehw::Disable);
  const size_t start = fakehw::findFrom(mark, fakehw::StartCrystal);
  assert(dis < fakehw::callCount && fakehw::calls[dis].us == seen);
  assert(start < fakehw::callCount && fakehw::calls[start].us == seen);
  assert(fakehw::callCount - mark < 10);  // no wait inside the pass
  assert(r.o.hfclkRestarts() == 1);
  for (int i = 0; i < 30; i++) {
    r.poll();
    if (fakehw::xtal != fakehw::Running) assert(fakehw::countFrom(mark, fakehw::StartRx) == 0);
  }
  const size_t rx = fakehw::findFrom(mark, fakehw::StartRx);
  assert(rx < fakehw::callCount);
  assert(fakehw::calls[rx].us >= seen + 800 && fakehw::calls[rx].us <= seen + 900);
  assert(r.o.state() == S::Listening);
  assert(r.o.hfclkRestarts() == 1);
  assert(fakehw::countFrom(mark, fakehw::StartCrystal) == 1);
  receive(r, 10, true);
  assert(takeFirst(r, 10));
  // No answer goes out off frequency.
  fakehw::stopCrystal();
  const uint8_t answer[10] = {1};
  assert(!r.o.send(answer, sizeof(answer)));
  assert(fakehw::txWithoutCrystal == 0);
}

static void stuck_link_hits_deadline() {
  fakehw::clear();
  Rig r(true);
  toListening(r);
  receive(r, 10, true);
  assert(takeFirst(r, 10));
  const uint8_t answer[30] = {7};
  const size_t mark = fakehw::callCount;
  const uint32_t sent = r.now;
  assert(r.o.send(answer, sizeof(answer)));
  fakehw::stuck = true;
  r.o.release();
  for (int i = 0; i < 300 && fakehw::findFrom(mark, fakehw::PowerReset) == fakehw::callCount; i++) r.poll();
  const size_t reset = fakehw::findFrom(mark, fakehw::PowerReset);
  assert(reset < fakehw::callCount);
  assert(fakehw::calls[reset].us - sent >= RadioOwner::LinkDeadlineUs);
  assert(fakehw::calls[reset].us - sent < RadioOwner::LinkDeadlineUs + 200);
  assert(fakehw::calls[reset + 1].fn == fakehw::LoadLink);
  assert(r.o.linkFaults() == 1);
  assert(!r.o.sendDone());
  r.poll();
  assert(r.o.state() == S::Listening);
  assert(fakehw::findFrom(reset, fakehw::StartRx) < fakehw::callCount);
  receive(r, 20, true);
  assert(takeFirst(r, 20));
  r.o.release();
  r.poll();
  assert(r.o.state() == S::Listening);

  // A disable that never completes while stopping reception.
  fakehw::stuck = true;
  r.o.listen(false);
  r.poll();
  assert(r.o.state() == S::ToLink);
  const uint32_t stopped = r.now;
  const size_t mark2 = fakehw::callCount;
  for (int i = 0; i < 300 && fakehw::findFrom(mark2, fakehw::PowerReset) == fakehw::callCount; i++) r.poll();
  const size_t reset2 = fakehw::findFrom(mark2, fakehw::PowerReset);
  assert(reset2 < fakehw::callCount);
  assert(fakehw::calls[reset2].us - stopped >= RadioOwner::LinkDeadlineUs);
  assert(fakehw::calls[reset2].us - stopped < RadioOwner::LinkDeadlineUs + 200);
  assert(fakehw::calls[reset2 + 1].fn == fakehw::LoadLink);
  assert(r.o.linkFaults() == 2);
  assert(r.o.state() == S::LinkIdle);
}

static void reset_light_restores_light() {
  fakehw::clear();
  RemoteFrame::body(RemoteFrame::On, 0, 0, lightBody);
  Rig r(true);
  r.poll(false);
  r.o.beginFrame(lightBody);
  assert(fakehw::findLightTx(0) < fakehw::callCount);
  fakehw::stuck = true;
  for (int i = 0; i < 100; i++) {
    r.poll(false);
    assert(!r.o.frameDone());
  }
  const size_t mark = fakehw::callCount;
  r.o.resetLight();
  assert(fakehw::callCount - mark == 2);
  assert(fakehw::calls[mark].fn == fakehw::PowerReset);
  assert(fakehw::calls[mark + 1].fn == fakehw::LoadLight);
  assert(r.o.state() == S::Light);
  assert(fakehw::config == fakehw::Light);
  assert(r.o.frameDone());
}

// The watchdog while the radio is on the link: the link configuration comes back (never the
// light one) and reception is re-armed on the next pass.
static void reset_light_on_link_restores_link() {
  fakehw::clear();
  Rig r(true);
  toListening(r);
  assert(fakehw::config == fakehw::Link);
  const size_t mark = fakehw::callCount;
  r.o.resetLight();
  assert(fakehw::callCount - mark == 2);
  assert(fakehw::calls[mark].fn == fakehw::PowerReset);
  assert(fakehw::calls[mark + 1].fn == fakehw::LoadLink);
  assert(fakehw::config == fakehw::Link);
  assert(r.o.state() == S::LinkIdle);
  assert(r.o.frameDone());  // no light frame in progress
  r.poll();
  assert(r.o.state() == S::Listening);
  assert(fakehw::countFrom(mark, fakehw::StartRx) == 1);
  assert(fakehw::countFrom(mark, fakehw::LoadLight) == 0);
  receive(r, 60, true);
  assert(takeFirst(r, 60));
}

// A crystal that stops mid-answer cuts the answer: it is never reported sent.
static void crystal_stops_while_answering() {
  fakehw::clear();
  fakehw::xtalStartDelayUs = 800;
  Rig r(true);
  toListening(r);
  receive(r, 10, true);
  assert(takeFirst(r, 10));
  const uint8_t answer[30] = {7};
  assert(r.o.send(answer, sizeof(answer)));
  r.poll();
  assert(r.o.state() == S::Answering);
  const size_t mark = fakehw::callCount;
  fakehw::stopCrystal();
  r.poll();
  const size_t dis = fakehw::findFrom(mark, fakehw::Disable);
  assert(dis < fakehw::callCount && fakehw::calls[dis].us == r.now);
  assert(r.o.state() == S::ToLink);
  assert(r.o.hfclkRestarts() == 1);
  r.o.release();
  for (int i = 0; i < 40; i++) {
    r.poll();
    assert(!r.o.sendDone());
  }
  assert(fakehw::linkTxEnds == 0);
  assert(r.o.state() == S::Listening);
}

// A packet received but not yet taken when light work begins is dropped, not handed out later.
static void untaken_packet_dropped_by_light_work() {
  RemoteFrame::body(RemoteFrame::On, 0, 0, lightBody);
  fakehw::clear();
  Rig r(true);
  toListening(r);
  receive(r, 10, true);  // received, not taken
  const size_t mark = fakehw::callCount;
  r.o.beginFrame(lightBody);
  runFrame(r, mark);
  for (int i = 0; i < 5; i++) r.poll();
  assert(!takeAny(r));
  assert(r.o.state() == S::Listening);  // nothing held, so reception is armed again
  receive(r, 20, true);
  assert(takeFirst(r, 20));
}

// Even if told the sequencer is idle, the owner never leaves the light configuration while a
// frame is held for the crystal or still on the air.
static void light_kept_while_frame_pending_or_on_air() {
  RemoteFrame::body(RemoteFrame::On, 0, 0, lightBody);
  // On the air.
  {
    fakehw::clear();
    Rig r(true);
    r.o.listen(true);
    r.poll(false);
    assert(r.o.state() == S::Light);
    const size_t mark = fakehw::callCount;
    r.o.beginFrame(lightBody);
    assert(fakehw::findLightTx(mark) < fakehw::callCount);
    for (int i = 0; i < 100 && fakehw::lightTxEnds == 0; i++) {
      r.poll(true);
      assert(fakehw::countFrom(mark, fakehw::Disable) == 0 || fakehw::lightTxEnds == 1);
    }
    assert(fakehw::lightTxEnds == 1);
  }
  // Held for the crystal.
  {
    fakehw::clear();
    fakehw::xtalStartDelayUs = 800;
    Rig r(true);
    r.o.listen(true);
    r.poll(false);
    fakehw::stopCrystal();
    const size_t mark = fakehw::callCount;
    r.o.beginFrame(lightBody);
    assert(fakehw::findLightTx(mark) == fakehw::callCount);  // held
    for (int i = 0; i < 60 && fakehw::lightTxEnds == 0; i++) {
      r.poll(true);
      r.o.frameDone();
    }
    assert(fakehw::lightTxEnds == 1);
    assert(fakehw::txWithoutCrystal == 0);
  }
}

static void secondary_never_loads_light() {
  fakehw::clear();
  Rig r(false);
  assert(fakehw::callCount == 0);
  r.poll();
  assert(fakehw::calls[0].fn == fakehw::LoadLink);
  for (int cycle = 0; cycle < 3; cycle++) {
    uint8_t poll[40];
    for (size_t i = 0; i < sizeof(poll); i++) poll[i] = static_cast<uint8_t>(cycle + i);
    assert(r.o.state() == S::LinkIdle);
    assert(r.o.send(poll, sizeof(poll)));
    assert(!r.o.send(poll, sizeof(poll)));  // not free while answering
    for (int i = 0; i < 40 && !r.o.sendDone(); i++) r.poll();
    assert(r.o.sendDone());
    assert(fakehw::lastLinkTx[0] == sizeof(poll));
    assert(memcmp(fakehw::lastLinkTx + 1, poll, sizeof(poll)) == 0);
    r.o.listen(true);
    r.poll();
    assert(r.o.state() == S::Listening);
    if (cycle == 1) {
      // The outage stops the reception; it is re-armed once the crystal runs.
      fakehw::stopCrystal();
      r.poll();
      assert(r.o.state() == S::ToLink);
      for (int i = 0; i < 30 && r.o.state() != S::Listening; i++) r.poll();
      assert(r.o.state() == S::Listening);
    }
    receive(r, static_cast<uint8_t>(10 * cycle), true);
    assert(takeFirst(r, static_cast<uint8_t>(10 * cycle)));
    r.o.release();
    r.o.listen(false);
    for (int i = 0; i < 5; i++) r.poll();
    assert(r.o.state() == S::LinkIdle);
  }
  // A stuck poll is reset to the link configuration.
  const uint8_t poll[10] = {1};
  assert(r.o.send(poll, sizeof(poll)));
  fakehw::stuck = true;
  for (int i = 0; i < 300 && r.o.linkFaults() == 0; i++) r.poll();
  assert(r.o.linkFaults() == 1);
  assert(r.o.hfclkRestarts() == 1);
  assert(fakehw::countFrom(0, fakehw::LoadLight) == 0);
  assert(fakehw::countFrom(0, fakehw::LoadLink) == 2);
}

// Reception armed for ListenRearmUs without a packet is disabled and armed again; not a fault.
static void listen_rearms_after_silence() {
  fakehw::clear();
  Rig r(true);
  r.stepUs = 1000;
  toListening(r);
  const uint32_t armed = r.now;
  const size_t mark = fakehw::callCount;
  for (int i = 0; i < 2000 && r.o.rearms() == 0; i++) r.poll();
  assert(r.o.rearms() == 1);
  assert(r.now - armed >= RadioOwner::ListenRearmUs && r.now - armed < RadioOwner::ListenRearmUs + 2 * r.stepUs);
  assert(r.o.state() == S::ToLink);
  assert(fakehw::countFrom(mark, fakehw::Disable) == 1);
  for (int i = 0; i < 5 && r.o.state() != S::Listening; i++) r.poll();
  assert(r.o.state() == S::Listening);
  assert(fakehw::countFrom(mark, fakehw::StartRx) == 1);
  assert(r.o.linkFaults() == 0);
  receive(r, 50, true);  // the re-armed receiver works
  assert(takeFirst(r, 50));
  r.o.release();
}

// Each packet re-arms reception and restarts the limit, so a steady link never sees a re-arm.
static void no_rearm_while_packets_arrive() {
  fakehw::clear();
  Rig r(true);
  r.stepUs = 1000;
  toListening(r);
  for (int n = 0; n < 10; n++) {
    for (int i = 0; i < 900; i++) r.poll();  // 0.9 s of silence, then a packet
    receive(r, static_cast<uint8_t>(n), true);
    assert(takeFirst(r, static_cast<uint8_t>(n)));
    r.o.release();
    r.poll();
    assert(r.o.state() == S::Listening);
  }
  assert(r.o.rearms() == 0);
}

// A light frame begun while the re-arm's disable is still pending starts within SwitchBoundUs.
static void light_frame_during_rearm() {
  RemoteFrame::body(RemoteFrame::On, 0, 0, lightBody);
  fakehw::clear();
  fakehw::disableDelayUs = 300;
  Rig r(true);
  r.stepUs = 1000;
  toListening(r);
  for (int i = 0; i < 2000 && r.o.rearms() == 0; i++) r.poll();
  assert(r.o.rearms() == 1 && r.o.state() == S::ToLink);
  r.stepUs = 100;
  const size_t mark = fakehw::callCount;
  const uint32_t asked = r.now;
  r.o.beginFrame(lightBody);
  assert(r.o.state() == S::ToLight);
  const size_t tx = runFrame(r, mark);
  assert(fakehw::calls[tx].us - asked <= RadioOwner::SwitchBoundUs);
  assert(fakehw::calls[tx].hash == fakehw::fnv(lightBody, RemoteFrame::BodyBytes));
  assert(r.o.linkFaults() == 0);
}

// The secondary listens only for its 20 ms answer windows, so the 1 s limit is never reached.
static void secondary_windows_never_rearm() {
  fakehw::clear();
  Rig r(false);
  r.stepUs = 1000;
  r.poll();
  for (int cycle = 0; cycle < 50; cycle++) {
    const uint8_t poll[20] = {static_cast<uint8_t>(cycle)};
    assert(r.o.state() == S::LinkIdle);
    assert(r.o.send(poll, sizeof(poll)));
    r.o.listen(true);
    for (int i = 0; i < 20; i++) r.poll();
    r.o.listen(false);
    for (int i = 0; i < 80; i++) r.poll();
  }
  assert(fakehw::countFrom(0, fakehw::StartRx) == 50);
  assert(r.o.rearms() == 0);
}

int main() {
  light_only_matches_today();
  frame_preempts_listening();
  frame_preempts_answering();
  frame_during_switch();
  deaf_for_whole_sequence();
  held_packet_not_overwritten();
  held_packet_survives_preemption();
  rearm_after_every_outcome();
  completion_is_per_operation();
  crystal_stops_while_listening();
  stuck_link_hits_deadline();
  reset_light_restores_light();
  secondary_never_loads_light();
  reset_light_on_link_restores_link();
  crystal_stops_while_answering();
  untaken_packet_dropped_by_light_work();
  light_kept_while_frame_pending_or_on_air();
  listen_rearms_after_silence();
  no_rearm_while_packets_arrive();
  light_frame_during_rearm();
  secondary_windows_never_rearm();
  printf("radio_owner ok\n");
  return 0;
}
