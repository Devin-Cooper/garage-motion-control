#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../link_primary.h"

using namespace LinkFrame;

static const uint32_t PrimarySession = 0xA1B2C3D4;
static const uint8_t AllFlags = PollPresent | PollRadarLive | PollEnergyMode;

static size_t makePoll(uint32_t session, uint32_t counter, uint8_t flags, uint8_t *buf) {
  Poll p;
  memset(&p, 0, sizeof(p));
  p.session = session;
  p.counter = counter;
  p.flags = flags;
  p.triggerGate = 7;
  p.triggerEnergy = 1234;
  p.primarySession = PrimarySession;
  return encode(p, buf);
}

static PrimaryStatus status() {
  PrimaryStatus s;
  memset(&s, 0, sizeof(s));
  return s;
}

// Sends one poll; returns the answer length.
static size_t send(PrimaryLink &link, uint32_t session, uint32_t counter, uint8_t flags, uint32_t nowMs,
                   uint8_t *out = nullptr) {
  uint8_t buf[MaxPayload], answer[MaxPayload];
  const size_t n = makePoll(session, counter, flags, buf);
  const size_t length = link.receive(buf, n, -42, nowMs, status(), out ? out : answer);
  if (length) link.noteAnswerSent();  // as the role does when the radio takes the answer
  return length;
}

static void reseal(uint8_t *p, size_t n) {
  const uint16_t crc = RemoteFrame::crc16Kermit(p, n - 2);
  p[n - 2] = static_cast<uint8_t>(crc & 0xFF);
  p[n - 1] = static_cast<uint8_t>(crc >> 8);
}

static void answers_valid_poll() {
  PrimaryLink link(PrimarySession);
  uint8_t buf[MaxPayload], out[MaxPayload];
  const size_t n = makePoll(0x11223344, 9, AllFlags, buf);
  PrimaryStatus s = status();
  s.lightState = 3;
  s.localPresent = s.radarLive = s.energyMode = s.overrideOn = s.jp = s.paused = true;
  const size_t len = link.receive(buf, n, -55, 1000, s, out);
  assert(len > 0);
  Answer a;
  assert(decode(out, len, a) == Reject::None);
  assert(a.primarySession == PrimarySession && a.secondarySession == 0x11223344 && a.pollCounter == 9);
  assert(a.lightState == 3);
  assert(a.flags == (LocalPresent | RemoteInUse | RadarLive | EnergyMode | Override | Jp | RemoteEnabled | Paused));
  assert(a.commandNumber == 0 && a.replyState == ReplyNone && a.replyLength == 0 && a.replyCrc == 0);
  assert(a.replyOffset == 0 && a.chunkLength == 0 && a.recordCount == 0);
  // An answer is counted only once the role reports it handed to the radio, not when encoded.
  assert(link.counters().accepted == 1 && link.counters().answers == 0 && link.counters().lastRssi == -55);
  link.noteAnswerSent();
  assert(link.counters().answers == 1);
  assert(link.remoteTriggerGate() == 7 && link.remoteTriggerEnergy() == 1234);

  // Nothing set: only RemoteEnabled shows.
  PrimaryLink quiet(PrimarySession);
  const size_t q = send(quiet, 5, 1, 0, 0, out);
  assert(decode(out, q, a) == Reject::None);
  assert(a.flags == RemoteEnabled);
  quiet.setRemoteEnabled(false);
  const size_t r = send(quiet, 5, 2, AllFlags, 0, out);
  assert(decode(out, r, a) == Reject::None);
  assert(a.flags == 0);

  // One status flag at a time maps to exactly one answer bit.
  struct Case { bool PrimaryStatus::*field; uint8_t bit; };
  const Case cases[] = {{&PrimaryStatus::localPresent, LocalPresent}, {&PrimaryStatus::radarLive, RadarLive},
                        {&PrimaryStatus::energyMode, EnergyMode},     {&PrimaryStatus::overrideOn, Override},
                        {&PrimaryStatus::jp, Jp},                     {&PrimaryStatus::paused, Paused}};
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    PrimaryLink one(PrimarySession);
    PrimaryStatus st = status();
    st.*(cases[i].field) = true;
    const size_t n1 = makePoll(5, 1, 0, buf);
    const size_t len1 = one.receive(buf, n1, 0, 0, st, out);
    assert(decode(out, len1, a) == Reject::None);
    assert(a.flags == (cases[i].bit | RemoteEnabled));
  }
  // RemoteInUse alone comes from merged remote presence.
  PrimaryLink remote(PrimarySession);
  const size_t rl = send(remote, 5, 1, AllFlags, 0, out);
  assert(decode(out, rl, a) == Reject::None);
  assert(a.flags == (RemoteInUse | RemoteEnabled));
}

static void rejects_are_counted() {
  PrimaryLink link(PrimarySession);
  uint8_t good[MaxPayload], bad[MaxPayload], out[MaxPayload];
  const size_t n = makePoll(1, 1, AllFlags, good);
  const PrimaryStatus s = status();
  // Establish a session first; rejects must leave it untouched.
  assert(link.receive(good, n, -30, 1000, s, out) > 0);

  assert(link.receive(good, PollFixed - 1, -99, 5000, s, out) == 0);  // Length

  memcpy(bad, good, n);
  bad[0] = Version + 1;
  reseal(bad, n);
  assert(link.receive(bad, n, -99, 5000, s, out) == 0);  // Version

  memcpy(bad, good, n);
  bad[1] = KindAnswer;
  reseal(bad, n);
  assert(link.receive(bad, n, -99, 5000, s, out) == 0);  // Kind

  memcpy(bad, good, n);
  bad[6] ^= 0x01;
  assert(link.receive(bad, n, -99, 5000, s, out) == 0);  // Check

  const LinkCounters &c = link.counters();
  assert(c.rejected[static_cast<int>(Reject::None)] == 0);
  assert(c.rejected[static_cast<int>(Reject::Length)] == 1);
  assert(c.rejected[static_cast<int>(Reject::Version)] == 1);
  assert(c.rejected[static_cast<int>(Reject::Kind)] == 1);
  assert(c.rejected[static_cast<int>(Reject::Check)] == 1);
  assert(c.accepted == 1 && c.answers == 0 && c.staleCounter == 0 && c.retiredSession == 0);  // not handed to a radio
  assert(c.lastRssi == -30);
  assert(link.heard() && link.heardAgoMs(1500) == 500);
  assert(link.remotePresent(1500) && !link.remotePresent(4000));
  assert(link.remoteTriggerGate() == 7 && link.remoteTriggerEnergy() == 1234);
  assert(send(link, 1, 2, AllFlags, 1600) > 0);  // the session still works
}

// Same as send() but with its own gate and energy, to show refused polls store nothing.
static size_t sendOther(PrimaryLink &link, uint32_t session, uint32_t counter, uint32_t nowMs, int8_t rssi) {
  Poll p;
  memset(&p, 0, sizeof(p));
  p.session = session;
  p.counter = counter;
  p.flags = 0;
  p.triggerGate = 99;
  p.triggerEnergy = 4321;
  uint8_t buf[MaxPayload], out[MaxPayload];
  const size_t n = encode(p, buf);
  return link.receive(buf, n, rssi, nowMs, status(), out);
}

static void counter_must_increase() {
  PrimaryLink link(PrimarySession);
  assert(send(link, 5, 10, AllFlags, 1000) > 0);
  assert(sendOther(link, 5, 10, 2000, -90) == 0);
  assert(sendOther(link, 5, 9, 2500, -90) == 0);
  assert(link.counters().staleCounter == 2);
  assert(link.counters().accepted == 1 && link.counters().answers == 1);
  assert(link.counters().lastRssi == -42);
  assert(link.heardAgoMs(2999) == 1999);  // freshness not renewed
  assert(link.remoteTriggerGate() == 7 && link.remoteTriggerEnergy() == 1234);
  assert(link.remotePresent(3999) && !link.remotePresent(4000));  // flags not replaced either
  assert(send(link, 5, 11, AllFlags, 3000) > 0);
  assert(link.counters().accepted == 2);
}

static void new_session_retires_old() {
  PrimaryLink link(PrimarySession);
  assert(send(link, 0xA, 100, AllFlags, 0) > 0);
  assert(send(link, 0xB, 1, AllFlags, 10) > 0);  // new session, counter accepted whatever its value
  assert(sendOther(link, 0xA, 200, 20, -90) == 0);
  assert(link.counters().retiredSession == 1);
  assert(link.counters().accepted == 2 && link.counters().answers == 2 && link.counters().lastRssi == -42);
  assert(link.heardAgoMs(20) == 10);
  assert(link.remoteTriggerGate() == 7 && link.remoteTriggerEnergy() == 1234);
  assert(link.remotePresent(3009) && !link.remotePresent(3010));
  assert(send(link, 0xB, 2, AllFlags, 30) > 0);
  assert(link.counters().accepted == 3);

  // Only the last four retired sessions are remembered.
  PrimaryLink many(PrimarySession);
  for (uint32_t s = 1; s <= 6; s++) assert(send(many, s, 1, AllFlags, s) > 0);  // 1..5 retired, 6 current
  assert(send(many, 5, 9, AllFlags, 50) == 0);
  assert(send(many, 2, 9, AllFlags, 50) == 0);
  assert(many.counters().retiredSession == 2);
  assert(send(many, 1, 9, AllFlags, 50) > 0);  // forgotten: becomes current again
}

static void presence_needs_all_flags() {
  for (uint8_t flags = 0; flags < 8; flags++) {
    PrimaryLink link(PrimarySession);
    send(link, 1, 1, flags, 100);
    assert(link.remotePresent(100) == (flags == AllFlags));
  }
}

static void freshness_expires_at_3000() {
  PrimaryLink link(PrimarySession);
  send(link, 1, 1, AllFlags, 5000);
  assert(link.remotePresent(5000));
  assert(link.remotePresent(7999));
  assert(!link.remotePresent(8000));
}

static void freshness_across_rollover() {
  PrimaryLink link(PrimarySession);
  send(link, 1, 1, AllFlags, 0xFFFFFF00u);
  assert(link.remotePresent(0xFFFFFFFFu));
  assert(link.remotePresent(0));
  assert(link.remotePresent(0xFFFFFF00u + 2999u));
  assert(!link.remotePresent(0xFFFFFF00u + 3000u));
  assert(link.heardAgoMs(0xFFFFFF00u + 3000u) == 3000);
}

static void remote_off_forces_false() {
  PrimaryLink link(PrimarySession);
  assert(link.remoteEnabled());
  send(link, 1, 1, AllFlags, 0);
  assert(link.remotePresent(0));
  link.setRemoteEnabled(false);
  assert(!link.remoteEnabled() && !link.remotePresent(0));
  link.setRemoteEnabled(true);
  assert(link.remotePresent(0));
}

static void stale_presence_survives_rollover_of_silence() {
  PrimaryLink link(PrimarySession);
  const uint32_t t = 1000;
  send(link, 1, 1, AllFlags, t);
  link.tick(t);
  assert(link.remotePresent(t));
  for (uint32_t s = 1; s <= 5; s++) link.tick(t + s * 1000);  // silence passes the limit
  assert(!link.remotePresent(t + 5000));
  // The clock comes round so the unsigned age reads 100 ms: the latch keeps it false.
  const uint32_t wrapped = t + 100;
  link.tick(wrapped);
  assert(!link.remotePresent(wrapped));
  // A fresh accepted poll brings it back.
  send(link, 1, 2, AllFlags, wrapped);
  assert(link.remotePresent(wrapped));
}

static void silent_link_is_absent() {
  PrimaryLink link(PrimarySession);
  assert(!link.remotePresent(0) && !link.remotePresent(123456));
  assert(!link.heard());
  assert(link.heardAgoMs(5000) == 0xFFFFFFFFu);
}


// ---- commands ----

static const uint32_t Sec = 0x5EC0;

// Sends a poll carrying a command; decodes the answer into a. Returns the answer length.
static size_t sendCommand(PrimaryLink &link, uint32_t session, uint32_t counter, uint32_t primarySession,
                          uint16_t number, const char *text, uint16_t offset, Answer &a) {
  Poll p;
  memset(&p, 0, sizeof(p));
  p.session = session;
  p.counter = counter;
  p.primarySession = primarySession;
  p.commandNumber = number;
  p.replyOffset = offset;
  p.commandLength = static_cast<uint8_t>(strlen(text));
  memcpy(p.command, text, p.commandLength);
  uint8_t buf[MaxPayload], out[MaxPayload];
  const size_t n = encode(p, buf);
  const size_t len = link.receive(buf, n, -42, 0, status(), out);
  memset(&a, 0, sizeof(a));
  if (len) assert(decode(out, len, a) == Reject::None);
  return len;
}

static void runs_new_command_once() {
  PrimaryLink link(PrimarySession);
  Answer a;
  char text[MaxCommand + 1];
  uint16_t number = 0;
  uint32_t ticket = 0;
  assert(!link.takeCommand(text, number, ticket));
  assert(sendCommand(link, Sec, 1, PrimarySession, 1, "status", 0, a));
  assert(a.commandNumber == 1 && a.replyState == ReplyRunning && a.replyLength == 0 && a.chunkLength == 0);
  assert(link.lastCommandNumber() == 1);
  assert(link.takeCommand(text, number, ticket) && number == 1 && strcmp(text, "status") == 0);
  assert(ticket == link.reply().ticket());
  assert(!link.takeCommand(text, number, ticket));  // once
  // Repeats while running: still running, not handed out again.
  assert(sendCommand(link, Sec, 2, PrimarySession, 1, "status", 0, a));
  assert(a.commandNumber == 1 && a.replyState == ReplyRunning);
  assert(!link.takeCommand(text, number, ticket));
  link.reply().append(ticket, "light=off");
  link.reply().finish(ticket);
  assert(sendCommand(link, Sec, 3, PrimarySession, 1, "status", 0, a));
  assert(a.commandNumber == 1 && a.replyState == ReplyDone && a.replyLength == 10 && a.replyOffset == 0);
  assert(a.replyCrc == link.reply().crc() && a.chunkLength == 10 && memcmp(a.chunk, "light=off\n", 10) == 0);
  // At or past the end: done, no bytes.
  assert(sendCommand(link, Sec, 4, PrimarySession, 1, "status", 10, a));
  assert(a.replyState == ReplyDone && a.replyOffset == 10 && a.chunkLength == 0 && a.replyLength == 10);
  assert(sendCommand(link, Sec, 5, PrimarySession, 1, "status", 900, a));
  assert(a.replyState == ReplyDone && a.chunkLength == 0);
  assert(!link.takeCommand(text, number, ticket));
  // No command in the poll: no command section.
  assert(sendCommand(link, Sec, 6, PrimarySession, 0, "", 0, a));
  assert(a.commandNumber == 0 && a.replyState == ReplyNone && a.replyLength == 0);
  // A higher number replaces the stored command, even one still running.
  assert(sendCommand(link, Sec, 7, PrimarySession, 2, "radar read", 0, a));
  assert(link.takeCommand(text, number, ticket) && number == 2);
  assert(sendCommand(link, Sec, 8, PrimarySession, 5, "status", 0, a));
  assert(a.commandNumber == 5 && a.replyState == ReplyRunning && link.lastCommandNumber() == 5);
  link.reply().append(ticket, "late");  // number 2's output
  link.reply().finish(ticket);
  assert(link.reply().state() == ReplyRunning && link.reply().number() == 5);
  assert(link.takeCommand(text, number, ticket) && number == 5 && strcmp(text, "status") == 0);
}

static void wrong_primary_session_never_runs() {
  PrimaryLink link(PrimarySession);
  Answer a;
  char text[MaxCommand + 1];
  uint16_t number = 0;
  uint32_t ticket = 0;
  assert(sendCommand(link, Sec, 1, PrimarySession + 1, 1, "status", 0, a));
  assert(a.primarySession == PrimarySession && a.commandNumber == 0 && a.replyState == ReplyNone);
  assert(!link.takeCommand(text, number, ticket) && link.lastCommandNumber() == 0);
  assert(sendCommand(link, Sec, 2, 0, 1, "status", 0, a));
  assert(a.commandNumber == 0 && !link.takeCommand(text, number, ticket));
  // The right session runs it.
  assert(sendCommand(link, Sec, 3, PrimarySession, 1, "status", 0, a));
  assert(a.commandNumber == 1 && link.takeCommand(text, number, ticket));
}

static void equal_and_lower_numbers_never_run() {
  PrimaryLink link(PrimarySession);
  Answer a;
  char text[MaxCommand + 1];
  uint16_t number = 0;
  uint32_t ticket = 0;
  assert(sendCommand(link, Sec, 1, PrimarySession, 3, "status", 0, a));
  assert(link.takeCommand(text, number, ticket));
  link.reply().append(ticket, "ok");
  link.reply().finish(ticket);
  const uint16_t crc = link.reply().crc();
  // Equal number, same text: the stored reply, not a new run.
  assert(sendCommand(link, Sec, 2, PrimarySession, 3, "status", 0, a));
  assert(a.commandNumber == 3 && a.replyState == ReplyDone && a.replyCrc == crc && a.chunkLength == 3);
  assert(!link.takeCommand(text, number, ticket));
  // Equal number, different text: rejected, stored reply untouched.
  assert(sendCommand(link, Sec, 3, PrimarySession, 3, "statuz", 0, a));
  assert(a.commandNumber == 3 && a.replyState == ReplyRejected && a.chunkLength == 0 && a.replyLength == 0);
  assert(!link.takeCommand(text, number, ticket));
  assert(link.reply().state() == ReplyDone && link.reply().crc() == crc && link.reply().sameText("status", 6));
  // Lower numbers: rejected, whatever the text.
  assert(sendCommand(link, Sec, 4, PrimarySession, 2, "status", 0, a));
  assert(a.commandNumber == 2 && a.replyState == ReplyRejected);
  assert(sendCommand(link, Sec, 5, PrimarySession, 1, "other", 0, a));
  assert(a.commandNumber == 1 && a.replyState == ReplyRejected);
  assert(!link.takeCommand(text, number, ticket) && link.lastCommandNumber() == 3);
  assert(link.reply().number() == 3 && link.reply().crc() == crc);
  // The stored reply is still served.
  assert(sendCommand(link, Sec, 6, PrimarySession, 3, "status", 0, a));
  assert(a.replyState == ReplyDone && a.replyCrc == crc);
}

static void unprintable_text_rejected() {
  PrimaryLink link(PrimarySession);
  Answer a;
  char text[MaxCommand + 1];
  uint16_t number = 0;
  uint32_t ticket = 0;
  assert(sendCommand(link, Sec, 1, PrimarySession, 1, "", 0, a));
  assert(a.commandNumber == 1 && a.replyState == ReplyRejected);
  assert(sendCommand(link, Sec, 2, PrimarySession, 1, "a\tb", 0, a));
  assert(a.commandNumber == 1 && a.replyState == ReplyRejected);
  assert(sendCommand(link, Sec, 3, PrimarySession, 1, "a\x7f", 0, a));
  assert(a.replyState == ReplyRejected);
  assert(sendCommand(link, Sec, 4, PrimarySession, 1, "caf\xe9", 0, a));
  assert(a.replyState == ReplyRejected);
  assert(!link.takeCommand(text, number, ticket) && link.lastCommandNumber() == 0);
  assert(link.reply().state() == ReplyNone);
  // The same number with good text still runs: nothing was recorded.
  assert(sendCommand(link, Sec, 5, PrimarySession, 1, " ~", 0, a));
  assert(a.replyState == ReplyRunning && link.takeCommand(text, number, ticket) && strcmp(text, " ~") == 0);
}

static void refused_polls_touch_no_command_state() {
  PrimaryLink link(PrimarySession);
  Answer a;
  char text[MaxCommand + 1];
  uint16_t number = 0;
  uint32_t ticket = 0;
  assert(sendCommand(link, Sec, 10, PrimarySession, 1, "status", 0, a));
  assert(link.takeCommand(text, number, ticket));
  link.reply().finish(ticket);
  // Stale counter carrying a new command: no answer, nothing run.
  assert(sendCommand(link, Sec, 10, PrimarySession, 2, "other", 0, a) == 0);
  assert(sendCommand(link, Sec, 9, PrimarySession, 2, "other", 0, a) == 0);
  assert(!link.takeCommand(text, number, ticket) && link.lastCommandNumber() == 1);
  // A new secondary session resets the command state; the old one is retired.
  assert(sendCommand(link, Sec + 1, 1, PrimarySession, 0, "", 0, a));
  assert(link.lastCommandNumber() == 0 && link.reply().state() == ReplyNone);
  assert(sendCommand(link, Sec, 11, PrimarySession, 2, "other", 0, a) == 0);
  assert(!link.takeCommand(text, number, ticket) && link.lastCommandNumber() == 0);
  // The new session's command 1 runs fresh.
  assert(sendCommand(link, Sec + 1, 2, PrimarySession, 1, "status", 0, a));
  assert(a.replyState == ReplyRunning && link.takeCommand(text, number, ticket) && number == 1);
}

// A command accepted but not yet handed out is forgotten when a new secondary session appears.
static void new_session_drops_untaken_command() {
  PrimaryLink link(PrimarySession);
  Answer a;
  char text[MaxCommand + 1];
  uint16_t number = 0;
  uint32_t ticket = 0;
  assert(sendCommand(link, Sec, 1, PrimarySession, 1, "status", 0, a));
  assert(a.replyState == ReplyRunning);
  assert(sendCommand(link, Sec + 1, 1, PrimarySession, 0, "", 0, a));
  assert(!link.takeCommand(text, number, ticket));
  assert(sendCommand(link, Sec + 1, 2, PrimarySession, 1, "status", 0, a));
  assert(link.takeCommand(text, number, ticket) && number == 1 && strcmp(text, "status") == 0 && ticket != 0);
}

// A refused poll (stale counter, retired session, bad check) sends nothing, so it takes no rows.
static void refused_polls_keep_rows() {
  PrimaryLink link(PrimarySession);
  LogRows::RowMaker maker;
  assert(send(link, 0xA, 10, 0, 0));
  for (int i = 0; i < 3; i++) link.rows().push(maker.off(static_cast<uint32_t>(i)));
  assert(send(link, 0xA, 10, 0, 0) == 0);  // repeated counter
  assert(send(link, 0xA, 9, 0, 0) == 0);   // lower counter
  assert(link.rows().size() == 3);
  assert(send(link, 0xB, 1, 0, 0));        // new session: answered, rows go out
  assert(link.rows().size() == 0);
  for (int i = 0; i < 3; i++) link.rows().push(maker.off(static_cast<uint32_t>(i)));
  assert(send(link, 0xA, 11, 0, 0) == 0);  // retired session
  uint8_t buf[MaxPayload], out[MaxPayload];
  const size_t n = makePoll(0xB, 2, 0, buf);
  buf[3] ^= 1;  // bad check
  assert(link.receive(buf, n, -42, 0, status(), out) == 0);
  assert(link.rows().size() == 3);
  assert(send(link, 0xB, 2, 0, 0));
  assert(link.rows().size() == 0);
}

int main() {
  answers_valid_poll();
  rejects_are_counted();
  counter_must_increase();
  new_session_retires_old();
  presence_needs_all_flags();
  freshness_expires_at_3000();
  freshness_across_rollover();
  remote_off_forces_false();
  silent_link_is_absent();
  stale_presence_survives_rollover_of_silence();
  runs_new_command_once();
  wrong_primary_session_never_runs();
  equal_and_lower_numbers_never_run();
  unprintable_text_rejected();
  refused_polls_touch_no_command_state();
  new_session_drops_untaken_command();
  refused_polls_keep_rows();
  printf("link_primary ok\n");
  return 0;
}
