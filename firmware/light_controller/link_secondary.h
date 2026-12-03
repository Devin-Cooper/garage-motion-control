#pragma once
// Secondary side of the private link: builds a poll every 100 ms, accepts the
// primary's answer only if it names this session and the poll just sent, and
// tracks whether the link is up. Carries one forwarded command at a time and
// collects its reply. Pure: no hardware, no clock of its own (the caller
// passes millis()). The answer window is measured from buildPoll.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "command_reply.h"
#include "link_primary.h"

struct SecondaryStatus {
  bool present, radarLive, energyMode;
  uint8_t triggerGate;
  uint16_t triggerEnergy;
};

class SecondaryLink {
 public:
  static constexpr uint32_t PollIntervalMs = 100, AnswerWindowMs = 20, LinkLostMs = 3000;
  static constexpr uint32_t NoContactMs = 10000, CommandLimitMs = 30000;
  enum class Submit { Accepted, Busy, NoLink, TooLong, BadText, Exhausted };
  enum class Outcome { None, Done, NoReply, TimedOut, Restarted, Rejected, Damaged };

  explicit SecondaryLink(uint32_t session) : session_(session) {
    memset(&counters_, 0, sizeof(counters_));
    memset(&primary_, 0, sizeof(primary_));
  }

  bool pollDue(uint32_t nowMs) const { return !polled_ || nowMs - lastPollMs_ >= PollIntervalMs; }

  size_t buildPoll(uint32_t nowMs, const SecondaryStatus &status, uint8_t out[LinkFrame::MaxPayload]) {
    LinkFrame::Poll p;
    memset(&p, 0, sizeof(p));
    p.session = session_;
    p.counter = nextCounter_++;
    uint8_t flags = 0;
    if (status.present) flags |= LinkFrame::PollPresent;
    if (status.radarLive) flags |= LinkFrame::PollRadarLive;
    if (status.energyMode) flags |= LinkFrame::PollEnergyMode;
    p.flags = flags;
    p.triggerGate = status.triggerGate;
    p.triggerEnergy = status.triggerEnergy;
    p.primarySession = primarySession_;
    if (inFlight_) {
      p.primarySession = addressed_;
      p.commandNumber = commandNumber_;
      p.replyOffset = assembler_.nextOffset();
      p.commandLength = commandLength_;
      memcpy(p.command, command_, commandLength_);
    }
    lastPollMs_ = nowMs;
    polled_ = true;
    answered_ = false;
    pollsSent_++;
    return LinkFrame::encode(p, out);
  }

  bool listening(uint32_t nowMs) const { return polled_ && nowMs - lastPollMs_ < AnswerWindowMs; }

  void receive(const uint8_t *payload, size_t length, int8_t rssi, uint32_t nowMs) {
    LinkFrame::Answer a;
    const LinkFrame::Reject reject = LinkFrame::decode(payload, length, a);
    if (reject != LinkFrame::Reject::None) {
      counters_.rejected[static_cast<int>(reject)]++;
      return;
    }
    if (a.secondarySession != session_ || !polled_ || a.pollCounter != nextCounter_ - 1 || answered_ ||
        !listening(nowMs)) {
      counters_.staleCounter++;
      return;
    }
    answered_ = true;
    primary_ = a;
    primarySession_ = a.primarySession;
    known_ = true;
    lastAcceptMs_ = nowMs;
    expired_ = false;
    counters_.lastRssi = rssi;
    counters_.accepted++;
    if (inFlight_) commandAnswer(a, nowMs);
    deliverRecords(a);
  }

  // True only on a pass where link up/lost changed. Also ends a command that has run out of time.
  bool tick(uint32_t nowMs) {
    if (inFlight_ && nowMs - contactMs_ >= NoContactMs) end(Outcome::NoReply);
    if (inFlight_ && nowMs - submitMs_ >= CommandLimitMs) end(Outcome::TimedOut);
    // Latched: millis() jumps when the tick counter wraps (about every 48.5 days on this core), and an
    // age seen across the jump could otherwise read as fresh again.
    if (known_ && nowMs - lastAcceptMs_ >= LinkLostMs) expired_ = true;
    const bool up = known_ && !expired_ && nowMs - lastAcceptMs_ < LinkLostMs;
    const bool changed = up != up_;
    up_ = up;
    return changed;
  }

  // Called with each log record of an accepted answer, in order, once the record has passed
  // LogRows::decode; a record that fails discards the rest of that answer's records.
  void setRecordSink(void (*sink)(const uint8_t *record, uint8_t length)) { sink_ = sink; }

  bool linkUp() const { return up_; }
  bool primaryKnown() const { return known_; }
  const LinkFrame::Answer &primary() const { return primary_; }
  const LinkCounters &counters() const { return counters_; }
  uint32_t pollsSent() const { return pollsSent_; }

  // Starts forwarding one console line to the primary heard most recently. Busy while a command
  // is in flight or its outcome has not been taken, so an outcome is never lost.
  Submit submit(const char *text, uint32_t nowMs) {
    if (inFlight_ || outcome_ != Outcome::None) return Submit::Busy;
    if (!known_ || expired_ || nowMs - lastAcceptMs_ >= LinkLostMs) return Submit::NoLink;
    const size_t n = strlen(text);
    if (n > LinkFrame::MaxCommand) return Submit::TooLong;
    if (n == 0) return Submit::BadText;
    for (size_t i = 0; i < n; i++) {
      const uint8_t c = static_cast<uint8_t>(text[i]);
      if (c < 0x20 || c > 0x7E) return Submit::BadText;
    }
    if (commandNumber_ == 0xFFFF) return Submit::Exhausted;
    commandNumber_++;
    memcpy(command_, text, n);
    commandLength_ = static_cast<uint8_t>(n);
    addressed_ = primarySession_;
    submitMs_ = contactMs_ = nowMs;
    assembler_.begin(commandNumber_);
    inFlight_ = true;
    return Submit::Accepted;
  }

  // Each outcome once, then None. For Done, reply and length stay valid until the next submit.
  Outcome takeOutcome(uint16_t &number, const char *&reply, uint16_t &length) {
    const Outcome o = peekOutcome(number, reply, length);
    outcome_ = Outcome::None;
    return o;
  }

  // The outcome takeOutcome would return, without taking it (so the caller can wait for room to print it).
  Outcome peekOutcome(uint16_t &number, const char *&reply, uint16_t &length) const {
    const Outcome o = outcome_;
    if (o == Outcome::None) return o;
    number = commandNumber_;
    reply = o == Outcome::Done ? assembler_.text() : "";
    length = o == Outcome::Done ? assembler_.length() : 0;
    return o;
  }

  bool commandInFlight() const { return inFlight_; }
  // The number the last Accepted submit assigned (0 before the first); polls carry it while it is in flight.
  uint16_t commandNumber() const { return commandNumber_; }

 private:
  void end(Outcome o) {
    inFlight_ = false;
    outcome_ = o;
  }

  // Hands each record of an accepted answer to the sink, in order. A record that fails its checks
  // ends the answer's records: it and everything after it are discarded.
  void deliverRecords(const LinkFrame::Answer &a) const {
    if (sink_ == nullptr) return;
    size_t at = 0;
    for (uint8_t i = 0; i < a.recordCount && at < a.recordBytes; i++) {
      const uint8_t length = a.records[at];
      const uint8_t *record = a.records + at + 1;
      LogRows::Row row;
      if (at + 1 + length > a.recordBytes || !LogRows::decode(record, length, row)) return;
      sink_(record, length);
      at += 1 + static_cast<size_t>(length);
    }
  }

  // An accepted answer while a command is in flight.
  void commandAnswer(const LinkFrame::Answer &a, uint32_t nowMs) {
    if (a.primarySession != addressed_) {
      end(Outcome::Restarted);
      return;
    }
    if (a.commandNumber != commandNumber_) return;
    contactMs_ = nowMs;
    if (a.replyState == LinkFrame::ReplyRejected) {
      end(Outcome::Rejected);
    } else if (a.replyState == LinkFrame::ReplyDone) {
      const ReplyAssembler::Result r = assembler_.accept(a);
      if (r == ReplyAssembler::Result::Complete) end(Outcome::Done);
      else if (r == ReplyAssembler::Result::Damaged) end(Outcome::Damaged);
    }
  }

  uint32_t session_;
  uint32_t nextCounter_ = 1, lastPollMs_ = 0, lastAcceptMs_ = 0, primarySession_ = 0, pollsSent_ = 0;
  bool polled_ = false, answered_ = false, known_ = false, up_ = false, expired_ = false;
  LinkFrame::Answer primary_;
  LinkCounters counters_;
  // The command in flight (or the last one), and its outcome waiting to be taken.
  bool inFlight_ = false;
  uint16_t commandNumber_ = 0;  // last number assigned; the first is 1
  char command_[LinkFrame::MaxCommand] = {};
  uint8_t commandLength_ = 0;
  uint32_t addressed_ = 0, submitMs_ = 0, contactMs_ = 0;
  Outcome outcome_ = Outcome::None;
  ReplyAssembler assembler_;
  void (*sink_)(const uint8_t *record, uint8_t length) = nullptr;
};
