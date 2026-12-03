// Outgoing USB text: complete lines only, so a slow host never delays input polling.
// Pure unit: no Arduino dependency.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "remote_frame.h"

class UsbLines {
 public:
  static constexpr size_t Capacity = 4096;
  // Space kept free for one complete radar reply during a burst of status requests.
  static constexpr size_t ReplyReserve = 640;

  // True when line(text, reserve) would accept the text. Never counts a drop, so a caller
  // can wait for room and retry without inflating dropped().
  bool fits(const char *text, bool reserve = true) const {
    return queued_ + strlen(text) + 1 <= Capacity - (reserve ? ReplyReserve : 0);
  }

  // Queues the text and a newline, or nothing. A line that is refused counts a drop.
  // With reserve (the default) the last ReplyReserve bytes stay free for radar replies.
  bool line(const char *text, bool reserve = true) {
    if (!fits(text, reserve)) {
      ++dropped_;
      return false;
    }
    append(text);
    return true;
  }

  size_t pending(const uint8_t *&data) const {
    data = buffer_;
    return queued_;
  }

  void consumed(size_t count) {
    if (count > queued_) count = queued_;
    queued_ -= count;
    memmove(buffer_, buffer_ + count, queued_);
  }

  uint32_t dropped() const { return dropped_; }
  // Forwarded-command framing on the secondary. A reply (text: lines each ending in '\n', length
  // bytes) is queued as `R,<number>,begin`, its lines, then `R,<number>,end,<length>,<CRC>`, where
  // CRC is CRC-16/KERMIT of the text in four uppercase hex digits. A reply line that would read as
  // a frame line (`R,` or `L,` after any leading spaces) is queued with one extra leading space;
  // the length and CRC are of the text as given. All or nothing, ignoring the reply reserve; a
  // refused reply queues nothing and counts in droppedReplies().
  bool fitsFramedReply(uint16_t number, const char *text, uint16_t length) const {
    return queued_ + framedReplySize(number, text, length) <= Capacity;
  }

  bool framedReply(uint16_t number, const char *text, uint16_t length) {
    if (!fitsFramedReply(number, text, length)) {
      ++droppedReplies_;
      return false;
    }
    put("R,");
    putDecimal(number);
    put(",begin\n");
    for (size_t start = 0; start < length;) {
      const size_t end = lineEnd(text, length, start);
      if (forgesFrame(text + start, end - start)) put(" ");
      put(text + start, end - start);
      put("\n");
      start = end + 1;
    }
    put("R,");
    putDecimal(number);
    put(",end,");
    putDecimal(length);
    put(",");
    static const char hex[] = "0123456789ABCDEF";
    const uint16_t crc = RemoteFrame::crc16Kermit(reinterpret_cast<const uint8_t *>(text), length);
    for (int shift = 12; shift >= 0; shift -= 4) put(&hex[(crc >> shift) & 0xF], 1);
    put("\n");
    return true;
  }

  // Queues `R,<number>,error,<message>`, all or nothing like framedReply.
  bool fitsFramedError(uint16_t number, const char *message) const {
    return queued_ + 2 + decimalDigits(number) + 7 + strlen(message) + 1 <= Capacity;
  }

  bool framedError(uint16_t number, const char *message) {
    if (!fitsFramedError(number, message)) {
      ++droppedReplies_;
      return false;
    }
    put("R,");
    putDecimal(number);
    put(",error,");
    put(message);
    put("\n");
    return true;
  }

  uint32_t droppedReplies() const { return droppedReplies_; }

 private:
  static size_t decimalDigits(uint32_t value) {
    size_t digits = 1;
    while (value >= 10) {
      value /= 10;
      ++digits;
    }
    return digits;
  }

  // Index of the '\n' ending the line that starts at start, or length for an unterminated last line.
  static size_t lineEnd(const char *text, size_t length, size_t start) {
    size_t end = start;
    while (end < length && text[end] != '\n') ++end;
    return end;
  }

  static bool forgesFrame(const char *line, size_t size) {
    size_t i = 0;
    while (i < size && line[i] == ' ') ++i;
    return size - i >= 2 && (line[i] == 'R' || line[i] == 'L') && line[i + 1] == ',';
  }

  static size_t framedReplySize(uint16_t number, const char *text, uint16_t length) {
    const size_t digits = decimalDigits(number);
    size_t need = (2 + digits + 7) + (2 + digits + 5 + decimalDigits(length) + 1 + 4 + 1);
    for (size_t start = 0; start < length;) {
      const size_t end = lineEnd(text, length, start);
      need += (forgesFrame(text + start, end - start) ? 1 : 0) + (end - start) + 1;
      start = end + 1;
    }
    return need;
  }

  void put(const char *text, size_t size) {
    memcpy(buffer_ + queued_, text, size);
    queued_ += size;
  }
  void put(const char *text) { put(text, strlen(text)); }

  void putDecimal(uint32_t value) {
    char digits[10];
    size_t n = 0;
    do {
      digits[n++] = static_cast<char>('0' + value % 10);
      value /= 10;
    } while (value);
    while (n) put(&digits[--n], 1);
  }

  void append(const char *text) {
    const size_t len = strlen(text);
    memcpy(buffer_ + queued_, text, len);
    queued_ += len;
    buffer_[queued_++] = '\n';
  }

  uint8_t buffer_[Capacity];
  size_t queued_ = 0;
  uint32_t dropped_ = 0;
  uint32_t droppedReplies_ = 0;
};
