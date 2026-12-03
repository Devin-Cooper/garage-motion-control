#pragma once
// Packet codec for the private radio link between the secondary (poll) and
// the primary (answer). Pure: no hardware, no clock. All multi-byte fields are
// little-endian; the last two bytes are CRC-16/KERMIT over everything before.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "remote_frame.h"

namespace LinkFrame {

constexpr uint8_t Version = 1, KindPoll = 1, KindAnswer = 2;
constexpr size_t MaxPayload = 255, MaxCommand = 80, MaxChunk = 96, PollFixed = 25, AnswerFixed = 29;
constexpr size_t MaxRecordBytes = MaxPayload - AnswerFixed;

enum class Reject : uint8_t { None, Length, Version, Kind, Check, Count };
enum ReplyState : uint8_t { ReplyNone, ReplyRunning, ReplyDone, ReplyRejected };
enum PollFlag : uint8_t { PollPresent = 1, PollRadarLive = 2, PollEnergyMode = 4 };
enum AnswerFlag : uint8_t {
  LocalPresent = 1, RemoteInUse = 2, RadarLive = 4, EnergyMode = 8,
  Override = 16, Jp = 32, RemoteEnabled = 64, Paused = 128
};

struct Poll {
  uint32_t session, counter, primarySession;
  uint8_t flags, triggerGate;
  uint16_t triggerEnergy, commandNumber, replyOffset;
  uint8_t commandLength;
  char command[MaxCommand];
};

struct Answer {
  uint32_t primarySession, secondarySession, pollCounter;
  uint8_t lightState, flags;
  uint16_t commandNumber;
  uint8_t replyState;
  uint16_t replyLength, replyCrc, replyOffset;
  uint8_t chunkLength;
  uint8_t chunk[MaxChunk];
  uint8_t recordCount;
  uint8_t recordBytes;
  uint8_t records[MaxRecordBytes];  // [len][bytes]...
};

namespace detail {

struct Writer {
  uint8_t *out;
  size_t at;
  void u8(uint8_t v) { out[at++] = v; }
  void u16(uint16_t v) { u8(static_cast<uint8_t>(v & 0xFF)); u8(static_cast<uint8_t>(v >> 8)); }
  void u32(uint32_t v) { u16(static_cast<uint16_t>(v & 0xFFFF)); u16(static_cast<uint16_t>(v >> 16)); }
  void bytes(const void *p, size_t n) { memcpy(out + at, p, n); at += n; }
  size_t seal() {
    u16(RemoteFrame::crc16Kermit(out, at));
    return at;
  }
};

// Callers check remaining space before reading.
struct Reader {
  const uint8_t *in;
  size_t at;
  uint8_t u8() { return in[at++]; }
  uint16_t u16() { const uint16_t lo = u8(); return static_cast<uint16_t>(lo | (u8() << 8)); }
  uint32_t u32() { const uint32_t lo = u16(); return lo | (static_cast<uint32_t>(u16()) << 16); }
  void bytes(void *p, size_t n) { memcpy(p, in + at, n); at += n; }
};

// Length bounds, check, version, kind, in that order.
inline Reject header(const uint8_t *data, size_t length, size_t fixed, uint8_t kind) {
  if (data == nullptr || length < fixed || length > MaxPayload) return Reject::Length;
  const uint16_t want = RemoteFrame::crc16Kermit(data, length - 2);
  const uint16_t got = static_cast<uint16_t>(data[length - 2] | (data[length - 1] << 8));
  if (want != got) return Reject::Check;
  if (data[0] != Version) return Reject::Version;
  if (data[1] != kind) return Reject::Kind;
  return Reject::None;
}

}  // namespace detail

inline size_t encode(const Poll &in, uint8_t out[MaxPayload]) {
  if (in.commandLength > MaxCommand) return 0;
  detail::Writer w = {out, 0};
  w.u8(Version);
  w.u8(KindPoll);
  w.u32(in.session);
  w.u32(in.counter);
  w.u8(in.flags);
  w.u8(in.triggerGate);
  w.u16(in.triggerEnergy);
  w.u32(in.primarySession);
  w.u16(in.commandNumber);
  w.u16(in.replyOffset);
  w.u8(in.commandLength);
  w.bytes(in.command, in.commandLength);
  return w.seal();
}

inline size_t encode(const Answer &in, uint8_t out[MaxPayload]) {
  if (in.chunkLength > MaxChunk || in.recordBytes > MaxRecordBytes) return 0;
  if (AnswerFixed + in.chunkLength + in.recordBytes > MaxPayload) return 0;
  detail::Writer w = {out, 0};
  w.u8(Version);
  w.u8(KindAnswer);
  w.u32(in.primarySession);
  w.u32(in.secondarySession);
  w.u32(in.pollCounter);
  w.u8(in.lightState);
  w.u8(in.flags);
  w.u16(in.commandNumber);
  w.u8(in.replyState);
  w.u16(in.replyLength);
  w.u16(in.replyCrc);
  w.u16(in.replyOffset);
  w.u8(in.chunkLength);
  w.bytes(in.chunk, in.chunkLength);
  w.u8(in.recordCount);
  w.bytes(in.records, in.recordBytes);
  return w.seal();
}

inline Reject decode(const uint8_t *data, size_t length, Poll &out) {
  const Reject head = detail::header(data, length, PollFixed, KindPoll);
  if (head != Reject::None) return head;
  detail::Reader r = {data, 2};
  Poll p;
  memset(&p, 0, sizeof(p));
  p.session = r.u32();
  p.counter = r.u32();
  p.flags = r.u8();
  p.triggerGate = r.u8();
  p.triggerEnergy = r.u16();
  p.primarySession = r.u32();
  p.commandNumber = r.u16();
  p.replyOffset = r.u16();
  p.commandLength = r.u8();
  if (p.commandLength > MaxCommand) return Reject::Length;
  if (PollFixed + static_cast<size_t>(p.commandLength) != length) return Reject::Length;
  r.bytes(p.command, p.commandLength);
  out = p;
  return Reject::None;
}

inline Reject decode(const uint8_t *data, size_t length, Answer &out) {
  const Reject head = detail::header(data, length, AnswerFixed, KindAnswer);
  if (head != Reject::None) return head;
  const size_t end = length - 2;  // start of the check
  detail::Reader r = {data, 2};
  Answer a;
  memset(&a, 0, sizeof(a));
  a.primarySession = r.u32();
  a.secondarySession = r.u32();
  a.pollCounter = r.u32();
  a.lightState = r.u8();
  a.flags = r.u8();
  a.commandNumber = r.u16();
  a.replyState = r.u8();
  a.replyLength = r.u16();
  a.replyCrc = r.u16();
  a.replyOffset = r.u16();
  a.chunkLength = r.u8();
  if (a.replyState > ReplyRejected || a.chunkLength > MaxChunk) return Reject::Length;
  if (r.at + a.chunkLength + 1 > end) return Reject::Length;  // chunk plus the record count
  r.bytes(a.chunk, a.chunkLength);
  a.recordCount = r.u8();
  const size_t recordStart = r.at;
  for (uint8_t i = 0; i < a.recordCount; i++) {
    if (r.at >= end) return Reject::Length;
    const size_t span = 1 + static_cast<size_t>(data[r.at]);
    if (r.at + span > end) return Reject::Length;
    r.at += span;
  }
  if (r.at != end) return Reject::Length;  // trailing bytes
  const size_t bytes = end - recordStart;
  if (bytes > MaxRecordBytes) return Reject::Length;
  a.recordBytes = static_cast<uint8_t>(bytes);
  memcpy(a.records, data + recordStart, bytes);
  out = a;
  return Reject::None;
}

}  // namespace LinkFrame

// Each link end's packet counters (the secondary leaves answers at 0). Here rather than in
// link_primary.h so the log rows can report them.
struct LinkCounters {
  uint32_t accepted, answers, rejected[static_cast<int>(LinkFrame::Reject::Count)], staleCounter, retiredSession;
  int8_t lastRssi;
};
