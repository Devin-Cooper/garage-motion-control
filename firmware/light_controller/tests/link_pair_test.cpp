#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../control_loop.h"
#include "../log_rows.h"
#include "air.h"
#include "fake_radio.h"

using namespace LinkFrame;

static const uint32_t SecSession = 0x0BADF00D, PriSession = 0xA1B2C3D4;
static const uint32_t SecSession2 = 0x5EC02222, PriSession2 = 0xB2B2B2B2;

static SecondaryStatus status(bool present) {
  SecondaryStatus s;
  memset(&s, 0, sizeof(s));
  s.present = s.radarLive = s.energyMode = present;
  return s;
}

// The reply a fake command handler writes for a command: its text in every line, so a reply can
// never pass for another command's. "lines=N" in the text sets the line count (default 2).
static size_t replyFor(const char *text, char *out) {
  unsigned lines = 2;
  const char *k = strstr(text, "lines=");
  if (k) lines = static_cast<unsigned>(atoi(k + 6));
  size_t n = 0;
  for (unsigned i = 0; i < lines; i++)
    n += static_cast<size_t>(snprintf(out + n, 128, "%s #%02u ................\n", text, i));
  out[n] = '\0';
  return n;
}

// Fake command handler on the primary: counts executions per command text, takes each command
// once and writes its reply delayMs later.
struct Handler {
  static const size_t MaxTexts = 128;
  char texts[MaxTexts][MaxCommand + 1];
  uint8_t runCount[MaxTexts];
  size_t known;
  bool busy;
  uint32_t startMs, delayMs, runDelayMs, ticket;  // delayMs applies to commands taken from now on
  char text[MaxCommand + 1];

  Handler() : known(0), busy(false), startMs(0), delayMs(0), runDelayMs(0), ticket(0) {
    memset(texts, 0, sizeof(texts));
    memset(runCount, 0, sizeof(runCount));
    memset(text, 0, sizeof(text));
  }

  unsigned runs(const char *t) const {
    for (size_t i = 0; i < known; i++)
      if (strcmp(texts[i], t) == 0) return runCount[i];
    return 0;
  }

  void step(PrimaryLink &primary, uint32_t ms) {
    uint16_t number = 0;
    if (!busy && primary.takeCommand(text, number, ticket)) {
      size_t i = 0;
      while (i < known && strcmp(texts[i], text) != 0) i++;
      if (i == known) {
        assert(known < MaxTexts);
        strcpy(texts[known++], text);
      }
      runCount[i]++;
      busy = true;
      startMs = ms;
      runDelayMs = delayMs;
    }
    if (busy && ms - startMs >= runDelayMs) {
      // Writes to whichever primary is current now; a stale ticket must change nothing.
      char reply[ReplyStore::Capacity + 1];
      replyFor(text, reply);
      char *line = reply;
      for (char *nl = strchr(line, '\n'); nl; line = nl + 1, nl = strchr(line, '\n')) {
        *nl = '\0';
        primary.reply().append(ticket, line);
      }
      primary.reply().finish(ticket);
      busy = false;
    }
  }
};

// One secondary, one primary and an air, stepped one millisecond at a time.
struct Pair {
  SecondaryLink secondary;
  PrimaryLink primary;
  Air air;
  uint32_t ms;
  bool present;
  bool polling;
  uint32_t lastAcceptedMs;
  uint32_t lastAccepted;
  uint32_t lastPollSentMs;
  uint32_t slowAccepts;  // answers accepted 20 ms or more after their poll
  Handler handler;
  Poll lastPoll;  // the last poll sent, decoded, and its bytes
  uint8_t lastPollBytes[MaxPayload];
  size_t lastPollLength;

  explicit Pair(uint32_t seed) : secondary(SecSession), primary(PriSession), air(seed, secondary, primary),
                                 ms(0), present(true), polling(true), lastAcceptedMs(0), lastAccepted(0), lastPollSentMs(0),
                                 slowAccepts(0), lastPollLength(0) {
    memset(&lastPoll, 0, sizeof(lastPoll));
  }

  // Returns true when the secondary's link state changed on this step.
  bool step() {
    air.service(ms);
    if (polling && secondary.pollDue(ms)) {
      const size_t n = secondary.buildPoll(ms, status(present), lastPollBytes);
      lastPollLength = n;
      assert(decode(lastPollBytes, n, lastPoll) == Reject::None);
      air.sendPoll(lastPollBytes, n, ms);
      lastPollSentMs = ms;
    }
    handler.step(primary, ms);
    primary.tick(ms);
    const bool changed = secondary.tick(ms);
    if (secondary.counters().accepted != lastAccepted) {
      lastAccepted = secondary.counters().accepted;
      lastAcceptedMs = ms;
      if (ms - lastPollSentMs >= SecondaryLink::AnswerWindowMs) slowAccepts++;
    }
    ms++;
    return changed;
  }

  // Steps until the link is up and the secondary accepts the command.
  void submit(const char *text) {
    for (uint32_t limit = ms + 60000; ms != limit; step()) {
      const SecondaryLink::Submit r = secondary.submit(text, ms);
      if (r == SecondaryLink::Submit::Accepted) return;
      assert(r == SecondaryLink::Submit::NoLink);
    }
    assert(!"link never came up");
  }

  // Steps until the command's outcome; copies a Done reply into reply (NUL-terminated).
  SecondaryLink::Outcome outcome(char *reply = nullptr, uint16_t *number = nullptr) {
    for (uint32_t limit = ms + 40000; ms != limit;) {
      step();
      uint16_t n = 0, length = 0;
      const char *text = nullptr;
      const SecondaryLink::Outcome o = secondary.takeOutcome(n, text, length);
      if (o == SecondaryLink::Outcome::None) continue;
      assert(!secondary.commandInFlight());
      if (number) *number = n;
      if (reply) {
        reply[0] = '\0';
        if (o == SecondaryLink::Outcome::Done) {
          memcpy(reply, text, length);
          reply[length] = '\0';
        }
      }
      return o;
    }
    assert(!"no outcome within 40 s");
    return SecondaryLink::Outcome::None;
  }
};

static uint32_t rejectedTotal(const LinkCounters &c) {
  uint32_t total = 0;
  for (int i = 1; i < static_cast<int>(Reject::Count); i++) total += c.rejected[i];
  return total;
}

static void presence_reaches_primary_under_loss() {
  Pair pair(7);
  pair.air.dropPercent = 30;
  pair.present = false;
  for (int i = 0; i < 2000; i++) {
    pair.step();
    assert(!pair.primary.remotePresent(pair.ms - 1));
  }
  const uint32_t setAt = pair.ms;
  pair.present = true;
  uint32_t trueAt = 0;
  while (pair.ms < setAt + 1000 && !trueAt) {
    pair.step();
    if (pair.primary.remotePresent(pair.ms - 1)) trueAt = pair.ms - 1;
  }
  assert(trueAt != 0 && trueAt - setAt < 1000);
  for (int i = 0; i < 3000; i++) pair.step();
  assert(pair.primary.remotePresent(pair.ms - 1));
  assert(pair.air.toPrimary.dropped > 0 && pair.air.toSecondary.dropped > 0);

  const uint32_t clearAt = pair.ms;
  pair.present = false;
  uint32_t falseAt = 0;
  while (pair.ms < clearAt + 3100 && !falseAt) {
    pair.step();
    if (!pair.primary.remotePresent(pair.ms - 1)) falseAt = pair.ms - 1;
  }
  // This pins clearing through the polls; the 3000 ms limit itself is pinned by presence_expires_when_polls_stop.
  assert(falseAt != 0 && falseAt - clearAt <= 3100);
  for (int i = 0; i < 1000; i++) {
    pair.step();
    assert(!pair.primary.remotePresent(pair.ms - 1));
  }
}

// If the secondary vanishes while reporting presence, the primary lets go at the 3000 ms freshness limit.
static void presence_expires_when_polls_stop() {
  Pair pair(3);
  for (int i = 0; i < 500; i++) pair.step();
  assert(pair.primary.remotePresent(pair.ms - 1));
  const uint32_t heardAt = pair.ms - 1 - pair.primary.heardAgoMs(pair.ms - 1);
  pair.polling = false;
  for (uint32_t t = pair.ms; t < heardAt + 3000; t++) assert(pair.primary.remotePresent(t));
  assert(!pair.primary.remotePresent(heardAt + 3000));
  assert(!pair.primary.remotePresent(heardAt + 10000));
}

static void corruption_never_accepted() {
  // Both directions: nothing gets through.
  {
    Pair pair(11);
    pair.air.corruptPercent = 100;
    for (int i = 0; i < 60000; i++) pair.step();
    assert(pair.primary.counters().accepted == 0 && pair.secondary.counters().accepted == 0);
    assert(!pair.primary.heard() && !pair.primary.remotePresent(pair.ms));
    assert(pair.air.toPrimary.sent == pair.secondary.pollsSent());
    assert(pair.air.toPrimary.corrupted == pair.air.toPrimary.sent);
    assert(rejectedTotal(pair.primary.counters()) == pair.air.toPrimary.sent);
    assert(pair.primary.counters().rejected[static_cast<int>(Reject::Check)] > 0);
    assert(!pair.secondary.linkUp() && !pair.secondary.primaryKnown());
  }
  // Polls clean, answers always corrupt: the secondary must reject every one.
  {
    Pair pair(12);
    pair.air.corruptPercent = 100;
    pair.air.faultPolls = false;
    for (int i = 0; i < 60000; i++) pair.step();
    assert(pair.primary.counters().accepted > 500);
    assert(pair.air.toSecondary.sent == pair.primary.counters().answers);
    assert(pair.air.toSecondary.corrupted == pair.air.toSecondary.sent);
    assert(pair.secondary.counters().accepted == 0);
    assert(rejectedTotal(pair.secondary.counters()) > 0);
    assert(pair.secondary.counters().rejected[static_cast<int>(Reject::Check)] == pair.air.toSecondary.sent);
    assert(!pair.secondary.linkUp() && !pair.secondary.primaryKnown());
  }
}

static void duplicates_and_delays_change_nothing() {
  Pair pair(33);
  pair.air.dropPercent = 10;
  pair.air.duplicatePercent = 50;
  pair.air.delayPercent = 30;
  for (int i = 0; i < 60000; i++) pair.step();
  const uint32_t polls = pair.secondary.pollsSent();
  // The faults really happened, in both directions, and nothing was lost to a full queue.
  assert(pair.air.toPrimary.duplicated > 0 && pair.air.toSecondary.duplicated > 0);
  assert(pair.air.toPrimary.delayed > 0 && pair.air.toSecondary.delayed > 0);
  assert(pair.air.toPrimary.lost == 0 && pair.air.toSecondary.lost == 0);
  // Duplicated and delayed packets are refused, never double counted.
  assert(pair.primary.counters().accepted > 0 && pair.primary.counters().accepted <= polls);
  assert(pair.secondary.counters().accepted > 0 && pair.secondary.counters().accepted <= polls);
  assert(pair.primary.counters().staleCounter > 0);
  assert(pair.secondary.counters().staleCounter > 0);
  assert(rejectedTotal(pair.primary.counters()) == 0 && rejectedTotal(pair.secondary.counters()) == 0);
  // No answer was accepted outside its 20 ms window (delayed answers arrive 30 ms or later).
  assert(pair.slowAccepts == 0);
  // Presence still tracks.
  assert(pair.primary.remotePresent(pair.ms - 1));
  pair.present = false;
  const uint32_t clearAt = pair.ms;
  uint32_t falseAt = 0;
  while (pair.ms < clearAt + 3100 && !falseAt) {
    pair.step();
    if (!pair.primary.remotePresent(pair.ms - 1)) falseAt = pair.ms - 1;
  }
  assert(falseAt != 0);
  assert(pair.air.toPrimary.lost == 0 && pair.air.toSecondary.lost == 0);
}

static void deaf_primary_recovers() {
  Pair pair(5);
  for (int i = 0; i < 2000; i++) pair.step();
  assert(pair.secondary.linkUp());

  pair.air.deaf = true;
  const uint32_t deafAt = pair.ms;
  const uint32_t lastGood = pair.lastAcceptedMs;
  uint32_t lostAt = 0;
  while (pair.ms < deafAt + 5500) {
    if (pair.step() && !pair.secondary.linkUp()) lostAt = pair.ms - 1;
  }
  assert(lostAt != 0);
  assert(lostAt - lastGood == SecondaryLink::LinkLostMs);
  assert(!pair.secondary.linkUp());

  pair.air.deaf = false;
  const uint32_t listenAt = pair.ms;
  uint32_t upAt = 0;
  while (pair.ms < listenAt + 1000 && !upAt) {
    if (pair.step() && pair.secondary.linkUp()) upAt = pair.ms - 1;
  }
  assert(upAt != 0 && upAt - listenAt <= 200);
}

// ---- primary independence ----

// Copy of the Rig in control_loop_test.cpp (that file is not a shared header); keep the two in step.
struct Rig {
  ControlLoop loop;
  RawInputs raw;
  uint32_t ms;
  bool feed;

  Rig() : loop(fake::port(), RawInputs{false, false}, 0, 0), raw(RawInputs{false, false}), ms(0), feed(true) {}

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
};

enum class Mode { NoLink, Silent, Corrupt, Garbage, Clean };

// Local presence for the first 20 s of 300 s, then none while the lights are still on.
// Returns the frame count; the frames stay in fake::records.
static size_t runScript(Mode mode, LightState &finalState, uint32_t *garbageAccepted = nullptr,
                        uint32_t *rejected = nullptr) {
  fake::clear();
  Rig rig;
  Pair pair(21);
  if (mode == Mode::Corrupt) pair.air.corruptPercent = 100;
  if (mode == Mode::Garbage) pair.air.garbage = true;
  if (mode == Mode::Silent) pair.polling = false;
  for (uint32_t i = 0; i < 300000; i++) {
    if (i == 20000) rig.feed = false;
    if (mode != Mode::NoLink) {
      pair.step();
      rig.loop.setRemotePresence(pair.primary.remotePresent(rig.ms));
    }
    rig.pass();
  }
  finalState = rig.loop.machine().state();
  assert(fake::count <= fake::MaxRecords);
  if (garbageAccepted) *garbageAccepted = pair.primary.counters().accepted;
  if (rejected) *rejected = rejectedTotal(pair.primary.counters());
  return fake::count;
}

static bool sameFrames(const fake::Record *baseline, size_t count) {
  for (size_t i = 0; i < count; i++)
    if (memcmp(&fake::records[i], &baseline[i], sizeof(fake::Record)) != 0) return false;
  return true;
}

static void primary_independent_of_link() {
  static fake::Record baseline[fake::MaxRecords];
  LightState state;
  const size_t baselineCount = runScript(Mode::NoLink, state);
  assert(state == LightState::Off);
  assert(baselineCount > 60);
  memcpy(baseline, fake::records, sizeof(fake::Record) * baselineCount);

  uint32_t accepted = 0, rejected = 0;
  assert(runScript(Mode::Silent, state, &accepted) == baselineCount);
  assert(state == LightState::Off && accepted == 0);
  assert(sameFrames(baseline, baselineCount));

  assert(runScript(Mode::Corrupt, state, &accepted, &rejected) == baselineCount);
  assert(state == LightState::Off && accepted == 0 && rejected > 1000);
  assert(sameFrames(baseline, baselineCount));

  assert(runScript(Mode::Garbage, state, &accepted, &rejected) == baselineCount);
  assert(state == LightState::Off && accepted == 0 && rejected > 1000);
  assert(sameFrames(baseline, baselineCount));

  // Sensitivity: a clean link carrying presence throughout changes the recorded frames.
  const size_t cleanCount = runScript(Mode::Clean, state, &accepted);
  assert(accepted > 1000 && state != LightState::Off);
  bool differs = cleanCount != baselineCount;
  for (size_t i = 0; !differs && i < baselineCount; i++)
    differs = memcmp(&fake::records[i], &baseline[i], sizeof(fake::Record)) != 0;
  assert(differs);
}


// ---- commands ----

typedef SecondaryLink::Outcome Outcome;

static bool sameReply(const char *got, const char *text) {
  char want[ReplyStore::Capacity + 1];
  replyFor(text, want);
  return strcmp(got, want) == 0;
}

static void runs_once_under_loss() {
  Pair pair(1234);
  pair.air.dropPercent = 40;
  pair.air.duplicatePercent = 20;
  pair.air.delayPercent = 20;
  const int Commands = 50;
  char texts[Commands][MaxCommand + 1];
  unsigned done = 0, failed = 0, restarted = 0, noReply = 0;
  for (int i = 0; i < Commands; i++) {
    snprintf(texts[i], sizeof(texts[i]), "c%d lines=%d", i, i % 25);
    pair.handler.delayMs = (i % 3 == 0) ? 700 : 0;
    pair.submit(texts[i]);
    // Some commands lose the primary for 12 s, starting at a point that varies: the command may
    // or may not have run, and must end in a failure or a whole reply.
    if (i % 6 == 5) {
      const uint32_t deafAt = pair.ms + static_cast<uint32_t>(i * 37 % 400);
      while (pair.ms != deafAt) pair.step();
      pair.air.deaf = true;
      for (int k = 0; k < 12000; k++) pair.step();
      pair.air.deaf = false;
    }
    // One command loses the primary to a restart.
    if (i == 20) {
      for (int k = 0; k < 300; k++) pair.step();
      pair.primary = PrimaryLink(PriSession2);
    }
    char reply[ReplyStore::Capacity + 1];
    const Outcome o = pair.outcome(reply);
    if (o == Outcome::Done) {
      done++;
      assert(sameReply(reply, texts[i]));
      assert(pair.handler.runs(texts[i]) == 1);
    } else {
      failed++;
      if (o == Outcome::Restarted) restarted++;
      if (o == Outcome::NoReply) noReply++;
      assert(o == Outcome::NoReply || o == Outcome::Restarted || o == Outcome::TimedOut);
    }
  }
  for (int k = 0; k < 5000; k++) pair.step();  // anything still in the air lands
  for (int i = 0; i < Commands; i++) assert(pair.handler.runs(texts[i]) <= 1);
  assert(done >= 30 && failed >= 5 && restarted == 1 && noReply >= 4);
  assert(pair.air.toPrimary.dropped > 0 && pair.air.toSecondary.dropped > 0);
  assert(pair.air.toPrimary.duplicated > 0 && pair.air.toSecondary.duplicated > 0);
  assert(pair.air.toPrimary.delayed > 0 && pair.air.toSecondary.delayed > 0);
  assert(pair.primary.counters().staleCounter > 0);
}

static void primary_restart_after_run() {
  Pair pair(41);
  for (int i = 0; i < 500; i++) pair.step();
  // Polls get through; every answer is lost.
  pair.air.faultPolls = false;
  pair.air.dropPercent = 100;
  pair.submit("status");
  while (pair.handler.runs("status") == 0 || pair.handler.busy) pair.step();
  assert(pair.primary.reply().state() == ReplyDone);
  for (int i = 0; i < 300; i++) pair.step();
  assert(pair.secondary.commandInFlight());
  // The primary restarts with a new session; answers flow again.
  pair.primary = PrimaryLink(PriSession2);
  pair.air.dropPercent = 0;
  assert(pair.outcome() == Outcome::Restarted);
  assert(pair.handler.runs("status") == 1);
  assert(pair.primary.lastCommandNumber() == 0);
  // Polls built from now on no longer carry it, and the new primary never runs it.
  const uint32_t endedAt = pair.ms;
  for (int i = 0; i < 2000; i++) {
    pair.step();
    assert(pair.lastPollSentMs < endedAt || pair.lastPoll.commandNumber == 0);
  }
  assert(pair.lastPollSentMs >= endedAt);
  assert(pair.handler.runs("status") == 1 && pair.primary.lastCommandNumber() == 0);
  // The next command goes to the new primary.
  pair.submit("next");
  char reply[ReplyStore::Capacity + 1];
  assert(pair.outcome(reply) == Outcome::Done && sameReply(reply, "next"));
}

static size_t handPoll(Pair &pair, uint32_t counter, uint16_t number, const char *text, Answer &a) {
  Poll p;
  memset(&p, 0, sizeof(p));
  p.session = SecSession;
  p.counter = counter;
  p.primarySession = PriSession;
  p.commandNumber = number;
  p.commandLength = static_cast<uint8_t>(strlen(text));
  memcpy(p.command, text, p.commandLength);
  uint8_t buf[MaxPayload], out[MaxPayload];
  const size_t n = pair.primary.receive(buf, encode(p, buf), -50, pair.ms, pair.air.primaryStatus, out);
  if (n) assert(decode(out, n, a) == Reject::None);
  return n;
}

static void delayed_copy_of_old_command() {
  Pair pair(52);
  for (int i = 0; i < 500; i++) pair.step();
  uint8_t savedA[MaxPayload];
  size_t savedLength = 0;
  pair.submit("cmd A");
  char reply[ReplyStore::Capacity + 1];
  Outcome o = Outcome::None;
  while (o == Outcome::None) {
    pair.step();
    if (!savedLength && pair.lastPoll.commandNumber == 1) {
      memcpy(savedA, pair.lastPollBytes, pair.lastPollLength);
      savedLength = pair.lastPollLength;
    }
    uint16_t n, length;
    const char *text;
    o = pair.secondary.takeOutcome(n, text, length);
  }
  assert(o == Outcome::Done && savedLength > 0);
  pair.submit("cmd B");
  assert(pair.outcome(reply) == Outcome::Done && sameReply(reply, "cmd B"));
  assert(pair.handler.runs("cmd A") == 1 && pair.handler.runs("cmd B") == 1);
  assert(pair.primary.lastCommandNumber() == 2);
  const uint16_t crcB = pair.primary.reply().crc();

  // (1) The raw bytes of an old poll carrying A arrive again: refused by the poll counter rule.
  const uint32_t staleBefore = pair.primary.counters().staleCounter;
  pair.air.sendPoll(savedA, savedLength, pair.ms);
  assert(pair.primary.counters().staleCounter == staleBefore + 1);
  for (int i = 0; i < 1000; i++) pair.step();
  assert(pair.handler.runs("cmd A") == 1);

  // (2) A fresh poll (higher counter, same session) carrying A's old number and text: refused by
  // the command number rule.
  Answer a;
  assert(handPoll(pair, pair.secondary.pollsSent() + 1000, 1, "cmd A", a) > 0);
  assert(a.commandNumber == 1 && a.replyState == ReplyRejected && a.chunkLength == 0);
  for (int i = 0; i < 1000; i++) pair.step();
  assert(pair.handler.runs("cmd A") == 1 && pair.handler.runs("cmd B") == 1);
  assert(pair.primary.lastCommandNumber() == 2 && pair.primary.reply().number() == 2);
  assert(pair.primary.reply().state() == ReplyDone && pair.primary.reply().crc() == crcB);
}

static void same_number_different_text_rejected() {
  Pair pair(63);
  for (int i = 0; i < 500; i++) pair.step();
  pair.submit("detect show");
  char reply[ReplyStore::Capacity + 1];
  assert(pair.outcome(reply) == Outcome::Done && sameReply(reply, "detect show"));
  const uint16_t crc = pair.primary.reply().crc(), length = pair.primary.reply().length();
  Answer a;
  assert(handPoll(pair, pair.secondary.pollsSent() + 1000, 1, "detect save", a) > 0);
  assert(a.commandNumber == 1 && a.replyState == ReplyRejected);
  for (int i = 0; i < 1000; i++) pair.step();
  assert(pair.handler.runs("detect save") == 0 && pair.handler.runs("detect show") == 1);
  assert(pair.primary.reply().sameText("detect show", 11) && pair.primary.reply().state() == ReplyDone);
  assert(pair.primary.reply().crc() == crc && pair.primary.reply().length() == length);
  // The same number with the same text is served the stored reply, not run again.
  assert(handPoll(pair, pair.secondary.pollsSent() + 2000, 1, "detect show", a) > 0);
  assert(a.replyState == ReplyDone && a.replyCrc == crc && a.replyLength == length);
  for (int i = 0; i < 1000; i++) pair.step();
  assert(pair.handler.runs("detect show") == 1);
}

static void secondary_restart_mid_command() {
  Pair pair(74);
  for (int i = 0; i < 500; i++) pair.step();
  // A takes 2 s to run, so its output arrives after B has begun under the same number 1.
  pair.handler.delayMs = 2000;
  pair.submit("a lines=30");
  while (pair.handler.runs("a lines=30") == 0) pair.step();
  for (int i = 0; i < 200; i++) pair.step();
  assert(pair.primary.reply().state() == ReplyRunning);
  pair.secondary = SecondaryLink(SecSession2);
  pair.handler.delayMs = 0;
  pair.submit("b");
  assert(pair.handler.busy);  // A's handler is still running
  char reply[ReplyStore::Capacity + 1];
  uint16_t number = 0;
  assert(pair.outcome(reply, &number) == Outcome::Done);
  assert(number == 1);
  assert(sameReply(reply, "b") && strstr(reply, "a lines") == nullptr);
  assert(pair.handler.runs("a lines=30") == 1 && pair.handler.runs("b") == 1);
}

static void reply_never_crosses_commands() {
  Pair pair(85);
  for (int i = 0; i < 500; i++) pair.step();
  pair.submit("a lines=30");
  // A's reply is partly transferred when the primary goes deaf.
  while (!(pair.lastPoll.commandNumber == 1 && pair.lastPoll.replyOffset >= 3 * MaxChunk)) pair.step();
  pair.air.deaf = true;
  uint16_t number = 0;
  const uint32_t deafAt = pair.ms;
  assert(pair.outcome(nullptr, &number) == Outcome::NoReply && number == 1);
  assert(pair.ms - deafAt <= SecondaryLink::NoContactMs + 1);
  pair.air.deaf = false;
  pair.submit("b");
  assert(pair.lastPoll.commandNumber == 0 || pair.lastPoll.replyOffset == 0);
  char reply[ReplyStore::Capacity + 1];
  assert(pair.outcome(reply, &number) == Outcome::Done && number == 2);
  assert(sameReply(reply, "b") && strstr(reply, "a lines") == nullptr);
  assert(pair.handler.runs("a lines=30") == 1 && pair.handler.runs("b") == 1);
}

// Documents a forced secondary session collision: a restarted secondary draws the same session
// as before. Guaranteed: no command runs twice, and nothing it is shown fails its checks.
// Not guaranteed: (1) its polls are refused as stale until its counter passes the old one, so it
// sees no link for that long; (2) if it then sends the old command number with the same text, it
// is served the old run's stored reply rather than a new run (the text matches, so the reply is
// for that text, but it is not fresh); with different text it is rejected. A collision is a
// one-in-four-billion event per restart and this is accepted.
static void forced_session_collision() {
  Pair pair(96);
  for (int i = 0; i < 500; i++) pair.step();
  pair.submit("status");
  char reply[ReplyStore::Capacity + 1];
  assert(pair.outcome(reply) == Outcome::Done && sameReply(reply, "status"));
  for (int i = 0; i < 500; i++) pair.step();
  const uint32_t oldPolls = pair.secondary.pollsSent();
  pair.secondary = SecondaryLink(SecSession);  // same session as before
  const uint32_t restartAt = pair.ms;
  const uint32_t staleBefore = pair.primary.counters().staleCounter;
  while (!pair.secondary.linkUp()) pair.step();
  // (1) Refused until the new counter passed the old one.
  assert(pair.secondary.pollsSent() > oldPolls);
  assert(pair.ms - restartAt >= (oldPolls - 1) * SecondaryLink::PollIntervalMs);
  assert(pair.primary.counters().staleCounter >= staleBefore + oldPolls);
  // (2) Same number, same text: the stored reply, no second run.
  pair.submit("status");
  uint16_t number = 0;
  assert(pair.outcome(reply, &number) == Outcome::Done && number == 1 && sameReply(reply, "status"));
  assert(pair.handler.runs("status") == 1);
  // A new number runs normally.
  pair.submit("other");
  assert(pair.outcome(reply, &number) == Outcome::Done && number == 2 && sameReply(reply, "other"));
  assert(pair.handler.runs("other") == 1 && pair.handler.runs("status") == 1);

  // Same number, different text: rejected.
  Pair p2(97);
  for (int i = 0; i < 500; i++) p2.step();
  p2.submit("status");
  assert(p2.outcome() == Outcome::Done);
  for (int i = 0; i < 500; i++) p2.step();
  p2.secondary = SecondaryLink(SecSession);
  while (!p2.secondary.linkUp()) p2.step();
  p2.submit("other");
  assert(p2.outcome() == Outcome::Rejected);
  assert(p2.handler.runs("other") == 0 && p2.handler.runs("status") == 1);
}

// Log records the secondary's sink received, decoded.
struct SinkLog {
  static const size_t Max = 2048;
  LogRows::Row rows[Max];
  size_t count;
};
static SinkLog sinkLog;
static void collectRecord(const uint8_t *record, uint8_t length) {
  LogRows::Row row;
  assert(LogRows::decode(record, length, row));
  assert(sinkLog.count < SinkLog::Max);
  sinkLog.rows[sinkLog.count++] = row;
}

static void rows_sent_once() {
  Pair pair(31);
  pair.air.dropPercent = 30;
  pair.secondary.setRecordSink(collectRecord);
  sinkLog.count = 0;
  LogRows::RowMaker maker;
  uint16_t peaks[RadarGateCount] = {};
  uint32_t sent = 0, lostInDroppedAnswers = 0;
  for (uint32_t k = 0; k < 25000; k++) {
    // One row every 50 ms for 20 s, then none while the queue empties.
    const uint8_t before = pair.primary.rows().size();
    uint8_t pushed = 0;
    if (k < 20000 && k % 50 == 0) {
      pair.primary.rows().push(maker.sec(pair.ms, true, static_cast<uint8_t>(k), peaks));
      sent++;
      pushed = 1;
    }
    const uint32_t answers = pair.primary.counters().answers, accepted = pair.secondary.counters().accepted;
    pair.step();
    const uint8_t popped = static_cast<uint8_t>(before + pushed - pair.primary.rows().size());
    if (pair.primary.counters().answers != answers && pair.secondary.counters().accepted == accepted)
      lostInDroppedAnswers += popped;  // placed in an answer the air dropped
  }
  assert(pair.primary.rows().size() == 0 && pair.primary.rows().dropped() == 0);
  assert(sent == 400);
  // Unique and in counter order.
  for (size_t i = 1; i < sinkLog.count; i++) assert(sinkLog.rows[i].counter > sinkLog.rows[i - 1].counter);
  assert(lostInDroppedAnswers > 0 && sinkLog.count > 200);
  assert(sinkLog.count + lostInDroppedAnswers == sent);
  // The gaps in the counter are exactly the rows lost with dropped answers.
  uint32_t gaps = sinkLog.rows[0].counter + (sent - 1 - sinkLog.rows[sinkLog.count - 1].counter);
  for (size_t i = 1; i < sinkLog.count; i++) gaps += sinkLog.rows[i].counter - sinkLog.rows[i - 1].counter - 1;
  assert(gaps == lostInDroppedAnswers);
  assert(pair.air.toSecondary.dropped > 0);
}

// Steps until the command's outcome, keeping the primary's queue topped up with `fill` rows and
// calling check after every accepted answer that carries a full reply chunk. Returns how many did.
template <typename Fill>
static uint32_t transferWithRows(Pair &pair, Fill fill, size_t minRecords, uint8_t kind) {
  uint32_t fullChunks = 0;
  for (uint32_t limit = pair.ms + 40000; pair.ms != limit;) {
    fill();
    const size_t had = sinkLog.count;
    const uint32_t accepted = pair.secondary.counters().accepted;
    pair.step();
    if (pair.secondary.counters().accepted != accepted && pair.secondary.primary().chunkLength == MaxChunk) {
      fullChunks++;
      assert(pair.secondary.primary().recordCount >= minRecords);
      assert(sinkLog.count - had == pair.secondary.primary().recordCount);
      for (size_t i = had; i < sinkLog.count; i++) assert(sinkLog.rows[i].kind == kind);
    }
    uint16_t number = 0, length = 0;
    const char *text = nullptr;
    const Outcome o = pair.secondary.takeOutcome(number, text, length);
    if (o == Outcome::None) continue;
    assert(o == Outcome::Done);
    char reply[ReplyStore::Capacity + 1];
    memcpy(reply, text, length);
    reply[length] = '\0';
    assert(sameReply(reply, "a lines=30"));
    return fullChunks;
  }
  assert(!"no outcome within 40 s");
  return 0;
}

static void rows_follow_reply_chunk() {
  Pair pair(41);
  pair.secondary.setRecordSink(collectRecord);
  sinkLog.count = 0;
  for (int i = 0; i < 500; i++) pair.step();
  LogRows::RowMaker maker;
  uint16_t peaks[RadarGateCount];
  for (size_t g = 0; g < RadarGateCount; g++) peaks[g] = 65535;
  pair.submit("a lines=30");
  const uint32_t full = transferWithRows(
      pair, [&]() { if (pair.primary.rows().size() < 8) pair.primary.rows().push(maker.sec(pair.ms, true, 255, peaks)); },
      2, LogRows::Sec);
  assert(full >= 5);
  assert(rejectedTotal(pair.secondary.counters()) == 0);
}

static void rows_never_block_an_answer() {
  Pair pair(52);
  pair.secondary.setRecordSink(collectRecord);
  sinkLog.count = 0;
  for (int i = 0; i < 500; i++) pair.step();
  LogRows::RowMaker maker;
  pair.submit("a lines=30");
  // The queue stays full of the largest rows there are.
  const uint32_t full = transferWithRows(
      pair,
      [&]() {
        while (pair.primary.rows().size() < LogRows::RowQueue::Capacity)
          pair.primary.rows().push(maker.set(pair.ms, "0123456789012345678901234567890123456789"));
      },
      1, LogRows::Set);
  assert(full >= 5);
  for (int i = 0; i < 10000; i++) {
    while (pair.primary.rows().size() < LogRows::RowQueue::Capacity)
      pair.primary.rows().push(maker.set(pair.ms, "0123456789012345678901234567890123456789"));
    pair.step();
  }
  // Every accepted poll was answered, and every answer was accepted.
  const LinkCounters &p = pair.primary.counters(), &s = pair.secondary.counters();
  assert(p.accepted > 100 && p.answers == p.accepted && s.accepted == p.answers);
  assert(rejectedTotal(s) == 0 && s.staleCounter == 0);
}

static void bad_record_discards_rest() {
  SecondaryLink secondary(SecSession);
  secondary.setRecordSink(collectRecord);
  sinkLog.count = 0;
  LogRows::RowMaker maker;
  uint16_t peaks[RadarGateCount] = {};
  uint32_t now = 0;
  for (int round = 0; round < 2; round++) {
    uint8_t buf[MaxPayload];
    const size_t pn = secondary.buildPoll(now, status(false), buf);
    Poll poll;
    assert(decode(buf, pn, poll) == Reject::None);
    Answer a;
    memset(&a, 0, sizeof(a));
    a.primarySession = PriSession;
    a.secondarySession = SecSession;
    a.pollCounter = poll.counter;
    const LogRows::Row rows[3] = {maker.off(now), maker.sec(now, true, 3, peaks), maker.on(now, 2, 99)};
    for (int i = 0; i < 3; i++) {
      uint8_t *rec = a.records + a.recordBytes + 1;
      size_t n = LogRows::encode(rows[i], rec);
      if (round == 0 && i == 1) {
        rec[7] = 33;  // one field byte short for a sec row; the record's length still agrees
        n -= 1;
      }
      a.records[a.recordBytes] = static_cast<uint8_t>(n);
      a.recordBytes = static_cast<uint8_t>(a.recordBytes + 1 + n);
      a.recordCount++;
    }
    const size_t an = encode(a, buf);
    assert(an != 0);
    const size_t had = sinkLog.count;
    secondary.receive(buf, an, -50, now + 2);
    assert(secondary.counters().accepted == static_cast<uint32_t>(round + 1));
    if (round == 0) {
      assert(sinkLog.count == had + 1 && sinkLog.rows[had].counter == rows[0].counter);
    } else {
      assert(sinkLog.count == had + 3);  // the next answer is read whole again
      for (int i = 0; i < 3; i++) assert(sinkLog.rows[had + i].counter == rows[i].counter);
    }
    // The same answer again is not accepted, and delivers nothing.
    secondary.receive(buf, an, -50, now + 3);
    assert(sinkLog.count == (round == 0 ? had + 1 : had + 3));
    now += SecondaryLink::PollIntervalMs;
  }
}

int main() {
  presence_reaches_primary_under_loss();
  presence_expires_when_polls_stop();
  corruption_never_accepted();
  duplicates_and_delays_change_nothing();
  deaf_primary_recovers();
  primary_independent_of_link();
  runs_once_under_loss();
  primary_restart_after_run();
  delayed_copy_of_old_command();
  same_number_different_text_rejected();
  secondary_restart_mid_command();
  reply_never_crosses_commands();
  forced_session_collision();
  rows_sent_once();
  rows_follow_reply_chunk();
  rows_never_block_an_answer();
  bad_record_discards_rest();
  printf("link_pair ok\n");
  return 0;
}
