#pragma once
// Primary side of the private link: checks each poll, tracks the secondary's
// session and counter, answers valid polls, reports remote presence, and
// accepts forwarded commands (each runs at most once) and serves their replies.
// Pure: no hardware, no clock of its own (the caller passes millis()).

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "command_reply.h"
#include "link_frame.h"
#include "log_rows.h"

struct PrimaryStatus {
  uint8_t lightState;
  bool localPresent, radarLive, energyMode, overrideOn, jp, paused;
};

class PrimaryLink {
 public:
  static constexpr uint32_t RemoteFreshMs = 3000;
  static constexpr size_t RetiredKept = 4;

  explicit PrimaryLink(uint32_t session) : session_(session) { memset(&counters_, 0, sizeof(counters_)); }

  // One received payload. Returns the answer length written to out, 0 for no answer.
  size_t receive(const uint8_t *payload, size_t length, int8_t rssi, uint32_t nowMs, const PrimaryStatus &status,
                 uint8_t out[LinkFrame::MaxPayload]) {
    LinkFrame::Poll poll;
    const LinkFrame::Reject reject = LinkFrame::decode(payload, length, poll);
    if (reject != LinkFrame::Reject::None) {
      counters_.rejected[static_cast<int>(reject)]++;
      return 0;
    }

    if (!heard_) {
      newSession(poll.session);
    } else if (poll.session == current_) {
      if (poll.counter <= lastCounter_) {
        counters_.staleCounter++;
        return 0;
      }
    } else if (isRetired(poll.session)) {
      counters_.retiredSession++;
      return 0;
    } else {
      retire(current_);
      newSession(poll.session);
    }

    heard_ = true;
    lastCounter_ = poll.counter;
    pollFlags_ = poll.flags;
    gate_ = poll.triggerGate;
    energy_ = poll.triggerEnergy;
    heardMs_ = nowMs;
    expired_ = false;
    counters_.accepted++;
    counters_.lastRssi = rssi;

    LinkFrame::Answer a;
    memset(&a, 0, sizeof(a));
    a.primarySession = session_;
    a.secondarySession = poll.session;
    a.pollCounter = poll.counter;
    a.lightState = status.lightState;
    uint8_t flags = 0;
    if (status.localPresent) flags |= LinkFrame::LocalPresent;
    if (remotePresent(nowMs)) flags |= LinkFrame::RemoteInUse;
    if (status.radarLive) flags |= LinkFrame::RadarLive;
    if (status.energyMode) flags |= LinkFrame::EnergyMode;
    if (status.overrideOn) flags |= LinkFrame::Override;
    if (status.jp) flags |= LinkFrame::Jp;
    if (remoteEnabled_) flags |= LinkFrame::RemoteEnabled;
    if (status.paused) flags |= LinkFrame::Paused;
    a.flags = flags;
    command(poll, a);
    const uint8_t taken = records(a);
    size_t n = LinkFrame::encode(a, out);
    if (n == 0 && a.recordCount != 0) {  // log rows must never stop an answer: send it without them
      a.recordCount = 0;
      a.recordBytes = 0;
      n = LinkFrame::encode(a, out);
    } else {
      LogRows::Row gone;
      for (uint8_t i = 0; i < taken; i++) rows_.pop(gone);  // placed (or unencodable): sent once, heard or not
    }
    return n;
  }

  // The role calls this when the radio accepted an answer for transmission (RadioOwner::send
  // returned true), so `answers` counts answers handed to the radio, not answers encoded (an encoded
  // answer may still be dropped at its deadline, abandoned for light work or refused by the radio).
  void noteAnswerSent() { counters_.answers++; }

  bool remotePresent(uint32_t nowMs) const {
    const uint8_t need = LinkFrame::PollPresent | LinkFrame::PollRadarLive | LinkFrame::PollEnergyMode;
    return remoteEnabled_ && heard_ && !expired_ && (pollFlags_ & need) == need && nowMs - heardMs_ < RemoteFreshMs;
  }

  // Call once per pass. Latches expiry: when the tick counter wraps (about every 48.5 days on this
  // core) millis() jumps, and an age seen across the jump could otherwise read as fresh again.
  void tick(uint32_t nowMs) {
    if (heard_ && nowMs - heardMs_ >= RemoteFreshMs) expired_ = true;
  }

  void setRemoteEnabled(bool on) { remoteEnabled_ = on; }
  bool remoteEnabled() const { return remoteEnabled_; }
  bool heard() const { return heard_; }
  uint32_t heardAgoMs(uint32_t nowMs) const { return heard_ ? nowMs - heardMs_ : 0xFFFFFFFFu; }
  uint8_t remoteTriggerGate() const { return gate_; }
  uint16_t remoteTriggerEnergy() const { return energy_; }
  const LinkCounters &counters() const { return counters_; }

  // This board's log rows waiting to ride in answers.
  LogRows::RowQueue &rows() { return rows_; }
  const LogRows::RowQueue &rows() const { return rows_; }

  // Hands out a newly accepted command once, as a NUL-terminated copy. The caller runs it, then
  // calls reply().append(ticket, line) for each output line and reply().finish(ticket); output carrying a ticket that is no longer current changes nothing.
  bool takeCommand(char text[LinkFrame::MaxCommand + 1], uint16_t &number, uint32_t &ticket) {
    if (!pending_) return false;
    pending_ = false;
    memcpy(text, reply_.command(), strlen(reply_.command()) + 1);
    number = reply_.number();
    ticket = reply_.ticket();
    return true;
  }
  ReplyStore &reply() { return reply_; }
  const ReplyStore &reply() const { return reply_; }
  uint16_t lastCommandNumber() const { return lastCommand_; }

 private:
  void newSession(uint32_t session) {
    current_ = session;
    lastCommand_ = 0;
    pending_ = false;
    reply_.clear();
  }

  static bool printable(const char *text, uint8_t length) {
    if (length == 0) return false;
    for (uint8_t i = 0; i < length; i++) {
      const uint8_t c = static_cast<uint8_t>(text[i]);
      if (c < 0x20 || c > 0x7E) return false;
    }
    return true;
  }

  // The answer's command section for an accepted poll. Runs (hands out) a command only if it is
  // addressed to this primary's session, printable, and numbered above the last one run.
  void command(const LinkFrame::Poll &poll, LinkFrame::Answer &a) {
    a.commandNumber = 0;
    a.replyState = LinkFrame::ReplyNone;
    if (poll.commandNumber == 0 || poll.primarySession != session_) return;
    a.commandNumber = poll.commandNumber;
    if (!printable(poll.command, poll.commandLength)) {
      a.replyState = LinkFrame::ReplyRejected;
      return;
    }
    if (poll.commandNumber > lastCommand_) {
      lastCommand_ = poll.commandNumber;
      reply_.begin(poll.commandNumber, poll.command, poll.commandLength);
      pending_ = true;
    } else if (poll.commandNumber < lastCommand_ || reply_.number() != poll.commandNumber ||
               !reply_.sameText(poll.command, poll.commandLength)) {
      a.replyState = LinkFrame::ReplyRejected;
      return;
    }
    a.replyState = reply_.state();
    if (reply_.state() != LinkFrame::ReplyDone) return;
    a.replyLength = reply_.length();
    a.replyCrc = reply_.crc();
    a.replyOffset = poll.replyOffset;
    a.chunkLength = reply_.chunk(poll.replyOffset, a.chunk);
  }

  // Fills the answer's records, after its reply section, with the oldest queued rows while each
  // still fits, stopping at the first that does not. Returns how many queued rows were used (a row
  // that cannot be encoded is counted so it is discarded); they are popped only once the answer has
  // encoded. At most Capacity rows are looked at.
  uint8_t records(LinkFrame::Answer &a) const {
    const size_t room = LinkFrame::MaxPayload - LinkFrame::AnswerFixed;
    if (a.chunkLength > LinkFrame::MaxChunk) return 0;
    const size_t space = room - a.chunkLength;
    uint8_t taken = 0;
    LogRows::Row row;
    while (rows_.peekAt(taken, row)) {
      uint8_t record[LogRows::MaxRecord];
      const size_t length = LogRows::encode(row, record);
      if (length != 0) {
        if (a.recordBytes + 1 + length > space) break;
        a.records[a.recordBytes] = static_cast<uint8_t>(length);
        memcpy(a.records + a.recordBytes + 1, record, length);
        a.recordBytes = static_cast<uint8_t>(a.recordBytes + 1 + length);
        a.recordCount++;
      }
      taken++;
    }
    return taken;
  }

  bool isRetired(uint32_t session) const {
    for (size_t i = 0; i < retiredCount_; i++)
      if (retired_[i] == session) return true;
    return false;
  }

  void retire(uint32_t session) {
    retired_[retiredNext_] = session;
    retiredNext_ = (retiredNext_ + 1) % RetiredKept;
    if (retiredCount_ < RetiredKept) retiredCount_++;
  }

  uint32_t session_;
  bool remoteEnabled_ = true;
  bool heard_ = false, expired_ = false;
  uint32_t current_ = 0, lastCounter_ = 0, heardMs_ = 0;
  uint8_t pollFlags_ = 0, gate_ = 0;
  uint16_t energy_ = 0;
  uint32_t retired_[RetiredKept] = {0, 0, 0, 0};
  size_t retiredNext_ = 0, retiredCount_ = 0;
  LinkCounters counters_;
  uint16_t lastCommand_ = 0;  // for the current secondary session; 0 = none
  bool pending_ = false;      // the stored command has not been handed out yet
  ReplyStore reply_;
  LogRows::RowQueue rows_;
};
