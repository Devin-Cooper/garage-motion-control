#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../link_secondary.h"

using namespace LinkFrame;

static const uint32_t Mine = 0x01020304, Theirs = 0xA1B2C3D4;

static SecondaryStatus status(bool present = true) {
  SecondaryStatus s;
  memset(&s, 0, sizeof(s));
  s.present = s.radarLive = s.energyMode = present;
  s.triggerGate = 9;
  s.triggerEnergy = 4321;
  return s;
}

static size_t answerTo(const uint8_t *poll, size_t n, uint32_t primarySession, uint8_t *out) {
  Poll p;
  assert(decode(poll, n, p) == Reject::None);
  Answer a;
  memset(&a, 0, sizeof(a));
  a.primarySession = primarySession;
  a.secondarySession = p.session;
  a.pollCounter = p.counter;
  a.lightState = 2;
  return encode(a, out);
}

static void polls_every_100ms() {
  SecondaryLink link(Mine);
  uint8_t buf[MaxPayload];
  assert(link.pollDue(0));
  const size_t n = link.buildPoll(0, status(), buf);
  Poll p;
  assert(decode(buf, n, p) == Reject::None);
  assert(p.session == Mine && p.counter == 1 && p.primarySession == 0);
  assert(p.flags == (PollPresent | PollRadarLive | PollEnergyMode));
  assert(p.triggerGate == 9 && p.triggerEnergy == 4321 && p.commandNumber == 0 && p.commandLength == 0);
  assert(link.pollsSent() == 1);
  assert(!link.pollDue(0) && !link.pollDue(99));
  assert(link.pollDue(100));
  const size_t n2 = link.buildPoll(100, status(false), buf);
  assert(decode(buf, n2, p) == Reject::None && p.counter == 2 && p.flags == 0);
  assert(link.pollsSent() == 2);
  assert(!link.pollDue(199) && link.pollDue(200));
}

static void poll_schedule_across_rollover() {
  SecondaryLink link(Mine);
  uint8_t buf[MaxPayload];
  const uint32_t t = 0xFFFFFFF0u;
  assert(link.pollDue(t));
  link.buildPoll(t, status(), buf);
  assert(!link.pollDue(t + 99));  // 0xFFFFFF53
  assert(link.pollDue(t + 100));  // wrapped to 0x54
  assert(link.pollDue(0x54));
  assert(!link.pollDue(0x53));
}

static void accepts_only_matching_answer() {
  SecondaryLink link(Mine);
  uint8_t poll[MaxPayload], ans[MaxPayload];
  const size_t pn = link.buildPoll(1000, status(), poll);
  assert(link.listening(1000) && link.listening(1019) && !link.listening(1020));

  // Wrong secondary session.
  Answer a;
  memset(&a, 0, sizeof(a));
  a.primarySession = Theirs;
  a.secondarySession = Mine + 1;
  a.pollCounter = 1;
  size_t n = encode(a, ans);
  link.receive(ans, n, -60, 1005);
  assert(link.counters().accepted == 0 && link.counters().staleCounter == 1);

  // Wrong poll counter.
  a.secondarySession = Mine;
  a.pollCounter = 2;
  n = encode(a, ans);
  link.receive(ans, n, -60, 1005);
  assert(link.counters().accepted == 0 && link.counters().staleCounter == 2);

  // Too late: outside the 20 ms window.
  n = answerTo(poll, pn, Theirs, ans);
  link.receive(ans, n, -60, 1020);
  assert(link.counters().accepted == 0 && link.counters().staleCounter == 3);
  assert(!link.primaryKnown());

  // Matching and in time.
  link.receive(ans, n, -61, 1019);
  assert(link.counters().accepted == 1 && link.counters().lastRssi == -61);
  assert(link.primaryKnown() && link.primary().primarySession == Theirs && link.primary().lightState == 2);

  // A repeat of the same answer is stale.
  link.receive(ans, n, -61, 1019);
  assert(link.counters().accepted == 1 && link.counters().staleCounter == 4);

  // An answer to an earlier poll, arriving inside the window of a later poll, is stale.
  uint8_t poll2[MaxPayload];
  link.buildPoll(1100, status(), poll2);
  link.receive(ans, n, -61, 1105);
  assert(link.counters().accepted == 1 && link.counters().staleCounter == 5);

  // Answers never counted on the secondary.
  assert(link.counters().answers == 0 && link.counters().retiredSession == 0);
}

static void rejects_counted_by_check() {
  SecondaryLink link(Mine);
  uint8_t poll[MaxPayload], ans[MaxPayload];
  const size_t pn = link.buildPoll(0, status(), poll);
  const size_t n = answerTo(poll, pn, Theirs, ans);
  ans[10] ^= 0x40;
  link.receive(ans, n, -60, 1);
  assert(link.counters().rejected[static_cast<int>(Reject::Check)] == 1);
  ans[10] ^= 0x40;  // restore
  ans[1] = KindPoll;  // right size and check, wrong kind
  const uint16_t crc = RemoteFrame::crc16Kermit(ans, n - 2);
  ans[n - 2] = static_cast<uint8_t>(crc & 0xFF);
  ans[n - 1] = static_cast<uint8_t>(crc >> 8);
  link.receive(ans, n, -60, 1);
  assert(link.counters().rejected[static_cast<int>(Reject::Kind)] == 1);
  link.receive(ans, 3, -60, 1);
  assert(link.counters().rejected[static_cast<int>(Reject::Length)] == 1);
  assert(link.counters().accepted == 0 && link.counters().staleCounter == 0);
}

static void link_up_then_lost_at_3000() {
  SecondaryLink link(Mine);
  uint8_t poll[MaxPayload], ans[MaxPayload];
  assert(!link.linkUp() && !link.tick(0));
  const size_t pn = link.buildPoll(5000, status(), poll);
  const size_t n = answerTo(poll, pn, Theirs, ans);
  link.receive(ans, n, -60, 5004);
  assert(link.tick(5004) && link.linkUp());
  assert(!link.tick(5005));
  assert(!link.tick(5004 + 2999) && link.linkUp());
  assert(link.tick(5004 + 3000) && !link.linkUp());
  assert(!link.tick(5004 + 3001));
}

static void link_up_survives_rollover_of_silence() {
  SecondaryLink link(Mine);
  uint8_t poll[MaxPayload], ans[MaxPayload];
  const uint32_t t = 5000;
  const size_t pn = link.buildPoll(t, status(), poll);
  link.receive(ans, answerTo(poll, pn, Theirs, ans), -60, t + 4);
  assert(link.tick(t + 4) && link.linkUp());
  for (uint32_t s = 1; s <= 5; s++) link.tick(t + 4 + s * 1000);  // silence passes the limit
  assert(!link.linkUp());
  // The clock comes round so the unsigned age reads 100 ms.
  const uint32_t wrapped = t + 4 + 100;
  assert(wrapped - (t + 4) == 100);
  assert(!link.tick(wrapped) && !link.linkUp());
  // A fresh accepted answer brings it back.
  uint8_t poll2[MaxPayload];
  const size_t pn2 = link.buildPoll(wrapped, status(), poll2);
  link.receive(ans, answerTo(poll2, pn2, Theirs, ans), -60, wrapped + 3);
  assert(link.tick(wrapped + 3) && link.linkUp());
}

static void primary_session_learned() {
  SecondaryLink link(Mine);
  uint8_t poll[MaxPayload], ans[MaxPayload];
  Poll p;
  size_t pn = link.buildPoll(0, status(), poll);
  assert(decode(poll, pn, p) == Reject::None && p.primarySession == 0);
  const size_t n = answerTo(poll, pn, Theirs, ans);
  link.receive(ans, n, -60, 3);
  pn = link.buildPoll(100, status(), poll);
  assert(decode(poll, pn, p) == Reject::None && p.primarySession == Theirs);
  // A rejected answer does not change what is learned.
  Answer a;
  memset(&a, 0, sizeof(a));
  a.primarySession = 0x55555555;
  a.secondarySession = Mine + 5;
  a.pollCounter = 2;
  uint8_t bad[MaxPayload];
  link.receive(bad, encode(a, bad), -60, 103);
  pn = link.buildPoll(200, status(), poll);
  assert(decode(poll, pn, p) == Reject::None && p.primarySession == Theirs);
}


// ---- commands ----

// Polls at nowMs and answers at nowMs + 3 with the given command section.
static Poll exchange(SecondaryLink &link, uint32_t nowMs, uint32_t primarySession, uint16_t number = 0,
                     uint8_t state = ReplyNone) {
  uint8_t poll[MaxPayload], ans[MaxPayload];
  const size_t pn = link.buildPoll(nowMs, status(), poll);
  Poll p;
  assert(decode(poll, pn, p) == Reject::None);
  Answer a;
  memset(&a, 0, sizeof(a));
  a.primarySession = primarySession;
  a.secondarySession = p.session;
  a.pollCounter = p.counter;
  a.commandNumber = number;
  a.replyState = state;
  link.receive(ans, encode(a, ans), -60, nowMs + 3);
  link.tick(nowMs + 3);
  return p;
}

static Poll pollOnly(SecondaryLink &link, uint32_t nowMs) {
  uint8_t poll[MaxPayload];
  Poll p;
  assert(decode(poll, link.buildPoll(nowMs, status(), poll), p) == Reject::None);
  return p;
}

static void submit_rejects_bad_text() {
  SecondaryLink link(Mine);
  exchange(link, 0, Theirs);
  char longText[82];
  memset(longText, 'a', 81);
  longText[81] = '\0';
  assert(link.submit(longText, 10) == SecondaryLink::Submit::TooLong);
  longText[5] = '\t';
  assert(link.submit(longText, 10) == SecondaryLink::Submit::TooLong);  // length is checked before the bytes
  longText[5] = 'a';
  longText[80] = '\0';  // exactly 80 is fine, checked last
  assert(link.submit("", 10) == SecondaryLink::Submit::BadText);
  assert(link.submit("radar\tread", 10) == SecondaryLink::Submit::BadText);
  assert(link.submit("caf\xe9", 10) == SecondaryLink::Submit::BadText);
  assert(link.submit("x\x7f", 10) == SecondaryLink::Submit::BadText);
  assert(!link.commandInFlight());
  Poll p = pollOnly(link, 100);
  assert(p.commandNumber == 0 && p.commandLength == 0);
  assert(link.submit(longText, 110) == SecondaryLink::Submit::Accepted);
  p = pollOnly(link, 200);
  assert(p.commandNumber == 1 && p.commandLength == 80 && memcmp(p.command, longText, 80) == 0);
}

static void submit_needs_link() {
  SecondaryLink link(Mine);
  assert(link.submit("status", 0) == SecondaryLink::Submit::NoLink);
  char tooLong[82];
  memset(tooLong, 'a', 81);
  tooLong[81] = '\0';
  assert(link.submit(tooLong, 0) == SecondaryLink::Submit::NoLink);  // the link is checked before the text
  pollOnly(link, 0);  // polled but never answered
  assert(link.submit("status", 50) == SecondaryLink::Submit::NoLink);
  exchange(link, 1000, Theirs);  // answer accepted at 1003
  assert(link.submit("status", 1003 + 2999) == SecondaryLink::Submit::Accepted);
  SecondaryLink later(Mine);
  exchange(later, 1000, Theirs);
  assert(later.submit("status", 1003 + 3000) == SecondaryLink::Submit::NoLink);
  // After the silence is latched, a wrapped clock still reads no link.
  SecondaryLink wrapped(Mine);
  exchange(wrapped, 1000, Theirs);
  wrapped.tick(1003 + 3000);
  assert(wrapped.submit("status", 1003 + 100) == SecondaryLink::Submit::NoLink);
  assert(!wrapped.commandInFlight());
  // Order: busy is checked before the link.
  assert(link.commandInFlight());
  assert(link.submit("status", 1003 + 5000) == SecondaryLink::Submit::Busy);
}

static void busy_while_in_flight() {
  SecondaryLink link(Mine);
  exchange(link, 0, Theirs);
  assert(link.submit("status", 10) == SecondaryLink::Submit::Accepted);
  assert(link.commandInFlight());
  assert(link.submit("other", 20) == SecondaryLink::Submit::Busy);
  assert(link.submit("", 20) == SecondaryLink::Submit::Busy);  // busy is checked first
  // Every poll carries the command, addressed to the primary session heard at submit time.
  for (uint32_t t = 100; t <= 500; t += 100) {
    const Poll p = exchange(link, t, Theirs, 1, ReplyRunning);
    assert(p.primarySession == Theirs && p.commandNumber == 1 && p.replyOffset == 0);
    assert(p.commandLength == 6 && memcmp(p.command, "status", 6) == 0);
  }
  uint16_t number = 99;
  const char *reply = "x";
  uint16_t length = 7;
  assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::None);
  // Rejected ends it; the next poll carries no command and a new submit gets the next number.
  exchange(link, 600, Theirs, 1, ReplyRejected);
  assert(!link.commandInFlight());
  // Peeking leaves the outcome waiting (and a new submit refused) until it is taken.
  for (int k = 0; k < 2; k++) {
    number = 99;
    assert(link.peekOutcome(number, reply, length) == SecondaryLink::Outcome::Rejected && number == 1);
  }
  assert(link.submit("other", 605) == SecondaryLink::Submit::Busy);
  assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::Rejected && number == 1);
  assert(link.peekOutcome(number, reply, length) == SecondaryLink::Outcome::None);
  assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::None);
  Poll p = pollOnly(link, 700);
  assert(p.commandNumber == 0 && p.commandLength == 0 && p.replyOffset == 0);
  exchange(link, 800, Theirs);
  assert(link.submit("other", 810) == SecondaryLink::Submit::Accepted);
  p = pollOnly(link, 900);
  assert(p.commandNumber == 2 && p.commandLength == 5);
}

static void restarted_primary_ends_command() {
  SecondaryLink link(Mine);
  exchange(link, 0, Theirs);
  assert(link.submit("status", 10) == SecondaryLink::Submit::Accepted);
  // An answer naming our command from a different primary session: restarted, never resent.
  exchange(link, 100, Theirs + 1, 1, ReplyRunning);
  uint16_t number = 0;
  const char *reply = nullptr;
  uint16_t length = 0;
  assert(!link.commandInFlight());
  assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::Restarted && number == 1);
  Poll p = pollOnly(link, 200);
  assert(p.commandNumber == 0 && p.primarySession == Theirs + 1);
  // A new command is addressed to the primary session heard when it was submitted.
  exchange(link, 300, Theirs + 1);
  assert(link.submit("status", 310) == SecondaryLink::Submit::Accepted);
  p = pollOnly(link, 400);
  assert(p.primarySession == Theirs + 1 && p.commandNumber == 2);
}

static void done_reply_is_returned() {
  SecondaryLink link(Mine);
  exchange(link, 0, Theirs);
  assert(link.submit("status", 10) == SecondaryLink::Submit::Accepted);
  const char *text = "light=off\n";
  uint8_t poll[MaxPayload], ans[MaxPayload];
  Poll p;
  assert(decode(poll, link.buildPoll(100, status(), poll), p) == Reject::None);
  Answer a;
  memset(&a, 0, sizeof(a));
  a.primarySession = Theirs;
  a.secondarySession = Mine;
  a.pollCounter = p.counter;
  a.commandNumber = 1;
  a.replyState = ReplyDone;
  a.replyLength = 10;
  a.replyCrc = RemoteFrame::crc16Kermit(reinterpret_cast<const uint8_t *>(text), 10);
  a.chunkLength = 10;
  memcpy(a.chunk, text, 10);
  // Done for some other command number is not ours.
  a.commandNumber = 2;
  link.receive(ans, encode(a, ans), -60, 103);
  assert(link.commandInFlight());
  assert(decode(poll, link.buildPoll(200, status(), poll), p) == Reject::None);
  a.pollCounter = p.counter;
  a.commandNumber = 1;
  link.receive(ans, encode(a, ans), -60, 203);
  assert(!link.commandInFlight());
  uint16_t number = 0, length = 0;
  const char *reply = nullptr;
  assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::Done);
  assert(number == 1 && length == 10 && memcmp(reply, text, 10) == 0);
  // The reply stays valid after the outcome is taken.
  assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::None);
  assert(memcmp(reply, text, 10) == 0);

  // A damaged reply is reported as damaged.
  SecondaryLink bad(Mine);
  exchange(bad, 0, Theirs);
  assert(bad.submit("status", 10) == SecondaryLink::Submit::Accepted);
  assert(decode(poll, bad.buildPoll(100, status(), poll), p) == Reject::None);
  a.pollCounter = p.counter;
  a.replyCrc ^= 1;
  bad.receive(ans, encode(a, ans), -60, 103);
  assert(bad.takeOutcome(number, reply, length) == SecondaryLink::Outcome::Damaged && number == 1);
}

static void no_contact_at_10000() {
  SecondaryLink link(Mine);
  exchange(link, 0, Theirs);
  const uint32_t t0 = 50;
  assert(link.submit("status", t0) == SecondaryLink::Submit::Accepted);
  uint16_t number = 0, length = 0;
  const char *reply = nullptr;
  // Answers keep coming but never name the command: no contact.
  for (uint32_t t = 100; t < t0 + 10000 - 3; t += 100) exchange(link, t, Theirs);
  link.tick(t0 + 9999);
  assert(link.commandInFlight() && link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::None);
  link.tick(t0 + 10000);
  assert(!link.commandInFlight());
  assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::NoReply && number == 1);
  link.tick(t0 + 30000);
  assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::None);

  // Contact (an answer naming the command, here still running) restarts the 10 s clock.
  SecondaryLink c(Mine);
  exchange(c, 0, Theirs);
  assert(c.submit("status", t0) == SecondaryLink::Submit::Accepted);
  exchange(c, 5000, Theirs, 1, ReplyRunning);  // contact at 5003
  c.tick(5003 + 9999);
  assert(c.commandInFlight());
  c.tick(5003 + 10000);
  assert(!c.commandInFlight() && c.takeOutcome(number, reply, length) == SecondaryLink::Outcome::NoReply);
}

static void overall_limit_at_30000() {
  SecondaryLink link(Mine);
  exchange(link, 0, Theirs);
  const uint32_t t0 = 50;
  assert(link.submit("radar read", t0) == SecondaryLink::Submit::Accepted);
  uint16_t number = 0, length = 0;
  const char *reply = nullptr;
  for (uint32_t t = 100; t < t0 + 30000 - 3; t += 100) exchange(link, t, Theirs, 1, ReplyRunning);
  link.tick(t0 + 29999);
  assert(link.commandInFlight());
  link.tick(t0 + 30000);
  assert(!link.commandInFlight());
  assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::TimedOut && number == 1);
  assert(pollOnly(link, t0 + 30001).commandNumber == 0);
}

static void timeouts_across_rollover() {
  uint16_t number = 0, length = 0;
  const char *reply = nullptr;
  // No-contact limit straddling the wrap.
  {
    SecondaryLink link(Mine);
    const uint32_t t0 = 0xFFFFFFFFu - 4000;
    exchange(link, t0 - 100, Theirs);
    assert(link.submit("status", t0) == SecondaryLink::Submit::Accepted);
    for (uint32_t s = 1; s <= 9; s++) {
      link.tick(t0 + s * 1000);  // wraps after 4 s
      assert(link.commandInFlight());
    }
    link.tick(t0 + 9999);
    assert(link.commandInFlight());
    link.tick(t0 + 10000);
    assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::NoReply);
    // Ended once: no later reading of the clock brings it back or fires again.
    for (uint32_t s = 0; s < 16; s++) {
      link.tick(t0 + s * 0x10000000u);
      assert(!link.commandInFlight() && link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::None);
    }
  }
  // Overall limit straddling the wrap with steady contact.
  {
    SecondaryLink link(Mine);
    const uint32_t t0 = 0xFFFFFFFFu - 10000;
    exchange(link, t0 - 100, Theirs);
    assert(link.submit("status", t0) == SecondaryLink::Submit::Accepted);
    for (uint32_t t = t0 + 100; t - t0 < 30000 - 3; t += 100) {
      exchange(link, t, Theirs, 1, ReplyRunning);
      assert(link.commandInFlight());
    }
    link.tick(t0 + 29999);
    assert(link.commandInFlight());
    link.tick(t0 + 30000);
    assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::TimedOut);
    link.tick(t0 + 5);  // the clock reads near the submit time again
    assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::None);
  }
}

static void exhausted_at_65535() {
  SecondaryLink link(Mine);
  uint32_t t = 0;
  exchange(link, t, Theirs);
  uint16_t number = 0, length = 0;
  const char *reply = nullptr;
  for (uint32_t n = 1; n <= 65535; n++) {
    assert(link.submit("s", t + 5) == SecondaryLink::Submit::Accepted);
    t += 100;
    exchange(link, t, Theirs, static_cast<uint16_t>(n), ReplyRejected);
    assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::Rejected && number == n);
  }
  assert(link.submit("s", t + 5) == SecondaryLink::Submit::Exhausted);
  assert(!link.commandInFlight());
  // Exhausted is checked after the text.
  assert(link.submit("", t + 5) == SecondaryLink::Submit::BadText);
}

static void submit_cannot_erase_untaken_outcome() {
  SecondaryLink link(Mine);
  exchange(link, 0, Theirs);
  assert(link.submit("status", 10) == SecondaryLink::Submit::Accepted);
  const char *text = "light=off\n";
  uint8_t poll[MaxPayload], ans[MaxPayload];
  Poll p;
  assert(decode(poll, link.buildPoll(100, status(), poll), p) == Reject::None);
  Answer a;
  memset(&a, 0, sizeof(a));
  a.primarySession = Theirs;
  a.secondarySession = Mine;
  a.pollCounter = p.counter;
  a.commandNumber = 1;
  a.replyState = ReplyDone;
  a.replyLength = 10;
  a.replyCrc = RemoteFrame::crc16Kermit(reinterpret_cast<const uint8_t *>(text), 10);
  a.chunkLength = 10;
  memcpy(a.chunk, text, 10);
  link.receive(ans, encode(a, ans), -60, 103);
  assert(!link.commandInFlight());
  // The outcome has not been taken: a new submit in the same pass must not erase it.
  assert(link.submit("other", 104) == SecondaryLink::Submit::Busy);
  uint16_t number = 0, length = 0;
  const char *reply = nullptr;
  assert(link.takeOutcome(number, reply, length) == SecondaryLink::Outcome::Done);
  assert(number == 1 && length == 10 && memcmp(reply, text, 10) == 0);
  assert(link.submit("other", 105) == SecondaryLink::Submit::Accepted);
  assert(pollOnly(link, 200).commandNumber == 2);
}

static void accepted_number_matches_poll() {
  SecondaryLink link(Mine);
  assert(link.commandNumber() == 0);
  exchange(link, 0, Theirs);
  assert(link.submit("", 10) == SecondaryLink::Submit::BadText);
  assert(link.commandNumber() == 0);  // a refused submit assigns nothing
  assert(link.submit("status", 10) == SecondaryLink::Submit::Accepted);
  const uint16_t first = link.commandNumber();
  Poll p = pollOnly(link, 100);
  assert(first == 1 && p.commandNumber == first);
  assert(link.submit("other", 110) == SecondaryLink::Submit::Busy);
  assert(link.commandNumber() == first);  // busy leaves it unchanged
  exchange(link, 200, Theirs, 1, ReplyRejected);
  uint16_t number;
  const char *reply;
  uint16_t length;
  link.takeOutcome(number, reply, length);
  exchange(link, 300, Theirs);
  assert(link.submit("other", 310) == SecondaryLink::Submit::Accepted);
  p = pollOnly(link, 400);
  assert(link.commandNumber() == 2 && p.commandNumber == link.commandNumber());
}

int main() {
  polls_every_100ms();
  poll_schedule_across_rollover();
  accepts_only_matching_answer();
  rejects_counted_by_check();
  link_up_then_lost_at_3000();
  link_up_survives_rollover_of_silence();
  primary_session_learned();
  submit_rejects_bad_text();
  submit_needs_link();
  busy_while_in_flight();
  restarted_primary_ends_command();
  done_reply_is_returned();
  no_contact_at_10000();
  overall_limit_at_30000();
  timeouts_across_rollover();
  exhausted_at_65535();
  submit_cannot_erase_untaken_outcome();
  accepted_number_matches_poll();
  printf("link_secondary ok\n");
  return 0;
}
