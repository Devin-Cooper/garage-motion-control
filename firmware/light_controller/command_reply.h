#pragma once
// Commands and replies over the private link. Pure: no hardware, no clock.
//
// ReplyStore (primary) holds the one stored command and its reply. A command's handler output is
// appended line by line and frozen by finish(); once frozen it never changes. Every begin() issues
// a new ticket, and append/finish act only with the ticket of the command currently stored
// and only while it is running, so output from a command that has since been replaced (even one
// with the same number from an earlier secondary session) can never reach a newer reply.
//
// ReplyAssembler (secondary) collects a done reply chunk by chunk, in order, and checks its CRC.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "link_frame.h"

class ReplyStore {
 public:
  static constexpr size_t Capacity = 2048;

  ReplyStore() : serial_(0) { clear(); }

  // Forgets the stored command; any ticket issued before stops working.
  void clear() {
    state_ = LinkFrame::ReplyNone;
    number_ = 0;
    ticket_ = 0;
    textLength_ = 0;
    text_[0] = '\0';
    length_ = 0;
    crc_ = 0;
    overflow_ = false;
  }

  // Stores a new command as running; the previous one, finished or not, is replaced.
  void begin(uint16_t number, const char *text, uint8_t textLength) {
    clear();
    if (textLength > LinkFrame::MaxCommand) textLength = LinkFrame::MaxCommand;
    state_ = LinkFrame::ReplyRunning;
    number_ = number;
    if (++serial_ == 0) serial_ = 1;  // 0 is never a valid ticket
    ticket_ = serial_;
    memcpy(text_, text, textLength);
    text_[textLength] = '\0';
    textLength_ = textLength;
  }

  // Adds one line and its '\n'. Ignored unless ticket names the running command.
  void append(uint32_t ticket, const char *line) {
    if (!running(ticket)) return;
    const size_t n = strlen(line);
    if (overflow_ || length_ + n + 1 > Capacity) {
      overflow_ = true;
      return;
    }
    memcpy(buffer_ + length_, line, n);
    length_ = static_cast<uint16_t>(length_ + n);
    buffer_[length_++] = '\n';
  }

  // Freezes the reply and computes its CRC. Output that overflowed becomes one error line.
  void finish(uint32_t ticket) {
    if (!running(ticket)) return;
    if (overflow_) {
      static const char tooLarge[] = "error reply too large\n";
      memcpy(buffer_, tooLarge, sizeof(tooLarge) - 1);
      length_ = sizeof(tooLarge) - 1;
    }
    crc_ = RemoteFrame::crc16Kermit(buffer_, length_);
    state_ = LinkFrame::ReplyDone;
  }

  LinkFrame::ReplyState state() const { return state_; }
  uint16_t number() const { return number_; }
  uint32_t ticket() const { return ticket_; }
  const char *command() const { return text_; }  // NUL-terminated
  bool sameText(const char *text, uint8_t length) const {
    return length == textLength_ && memcmp(text, text_, length) == 0;
  }
  uint16_t length() const { return length_; }
  uint16_t crc() const { return crc_; }

  // Up to MaxChunk bytes of the frozen reply from offset; 0 while running or at or past the end.
  uint8_t chunk(uint16_t offset, uint8_t out[LinkFrame::MaxChunk]) const {
    if (state_ != LinkFrame::ReplyDone || offset >= length_) return 0;
    size_t n = length_ - offset;
    if (n > LinkFrame::MaxChunk) n = LinkFrame::MaxChunk;
    memcpy(out, buffer_ + offset, n);
    return static_cast<uint8_t>(n);
  }

 private:
  bool running(uint32_t ticket) const {
    return state_ == LinkFrame::ReplyRunning && ticket != 0 && ticket == ticket_;
  }

  LinkFrame::ReplyState state_;
  uint16_t number_;
  uint32_t ticket_, serial_;
  char text_[LinkFrame::MaxCommand + 1];
  uint8_t textLength_;
  uint8_t buffer_[Capacity];
  uint16_t length_, crc_;
  bool overflow_;
};

class ReplyAssembler {
 public:
  static constexpr size_t Capacity = ReplyStore::Capacity;
  enum class Result { Progress, Complete, Damaged, Ignored };

  ReplyAssembler() { begin(0); }

  // Starts collecting the reply to command number.
  void begin(uint16_t number) {
    number_ = number;
    next_ = 0;
    total_ = 0;
    crc_ = 0;
    known_ = false;
    finished_ = false;
    text_[0] = '\0';
  }

  uint16_t nextOffset() const { return next_; }

  // Ignored unless the answer is done, names this command and carries the chunk at nextOffset().
  Result accept(const LinkFrame::Answer &a) {
    if (finished_ || a.replyState != LinkFrame::ReplyDone || a.commandNumber != number_ || a.replyOffset != next_)
      return Result::Ignored;
    if (a.replyLength > Capacity || (known_ && (a.replyLength != total_ || a.replyCrc != crc_)) ||
        static_cast<size_t>(next_) + a.chunkLength > a.replyLength || a.chunkLength > LinkFrame::MaxChunk)
      return damaged();
    known_ = true;
    total_ = a.replyLength;
    crc_ = a.replyCrc;
    memcpy(text_ + next_, a.chunk, a.chunkLength);
    next_ = static_cast<uint16_t>(next_ + a.chunkLength);
    if (next_ < total_) return Result::Progress;
    if (RemoteFrame::crc16Kermit(reinterpret_cast<const uint8_t *>(text_), total_) != crc_) return damaged();
    text_[total_] = '\0';
    finished_ = true;
    return Result::Complete;
  }

  const char *text() const { return text_; }  // NUL-terminated once complete
  uint16_t length() const { return next_; }    // bytes held

 private:
  Result damaged() {
    finished_ = true;
    return Result::Damaged;
  }

  uint16_t number_, next_, total_, crc_;
  bool known_, finished_;
  char text_[Capacity + 1];
};
