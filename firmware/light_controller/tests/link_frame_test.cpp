#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../link_frame.h"

using namespace LinkFrame;

static void reseal(uint8_t *p, size_t n) {
  const uint16_t crc = RemoteFrame::crc16Kermit(p, n - 2);
  p[n - 2] = static_cast<uint8_t>(crc & 0xFF);
  p[n - 1] = static_cast<uint8_t>(crc >> 8);
}

static Poll samplePoll() {
  Poll p;
  memset(&p, 0, sizeof(p));
  p.session = 0x11223344;
  p.counter = 0x55667788;
  p.primarySession = 0x99AABBCC;
  p.flags = PollPresent | PollEnergyMode;
  p.triggerGate = 0x5A;
  p.triggerEnergy = 0xBEEF;
  p.commandNumber = 0x1234;
  p.replyOffset = 0x0456;
  p.commandLength = MaxCommand;
  for (size_t i = 0; i < MaxCommand; i++) p.command[i] = static_cast<char>('a' + i % 26);
  return p;
}

static Answer sampleAnswer() {
  Answer a;
  memset(&a, 0, sizeof(a));
  a.primarySession = 0xA1B2C3D4;
  a.secondarySession = 0x01020304;
  a.pollCounter = 0xCAFEF00D;
  a.lightState = 3;
  a.flags = LocalPresent | Jp | Paused;
  a.commandNumber = 0x4321;
  a.replyState = ReplyDone;
  a.replyLength = 0x0700;
  a.replyCrc = 0xA55A;
  a.replyOffset = 0x0123;
  a.chunkLength = MaxChunk;
  for (size_t i = 0; i < MaxChunk; i++) a.chunk[i] = static_cast<uint8_t>(i * 3 + 1);
  a.recordCount = 2;
  a.records[0] = 3; a.records[1] = 7; a.records[2] = 8; a.records[3] = 9;
  a.records[4] = 5; a.records[5] = 1; a.records[6] = 2; a.records[7] = 3; a.records[8] = 4; a.records[9] = 5;
  a.recordBytes = 10;
  return a;
}

static void round_trip_poll() {
  const Poll in = samplePoll();
  uint8_t buf[MaxPayload];
  const size_t n = encode(in, buf);
  assert(n == PollFixed + MaxCommand);
  assert(buf[0] == Version && buf[1] == KindPoll);
  Poll out;
  assert(decode(buf, n, out) == Reject::None);
  assert(out.session == in.session && out.counter == in.counter);
  assert(out.primarySession == in.primarySession && out.flags == in.flags);
  assert(out.triggerGate == in.triggerGate && out.triggerEnergy == in.triggerEnergy);
  assert(out.commandNumber == in.commandNumber && out.replyOffset == in.replyOffset);
  assert(out.commandLength == in.commandLength);
  assert(memcmp(out.command, in.command, MaxCommand) == 0);
}

static void round_trip_answer() {
  const Answer in = sampleAnswer();
  uint8_t buf[MaxPayload];
  const size_t n = encode(in, buf);
  assert(n == AnswerFixed + MaxChunk + 10);
  assert(buf[0] == Version && buf[1] == KindAnswer);
  Answer out;
  assert(decode(buf, n, out) == Reject::None);
  assert(out.primarySession == in.primarySession && out.secondarySession == in.secondarySession);
  assert(out.pollCounter == in.pollCounter && out.lightState == in.lightState);
  assert(out.flags == in.flags && out.commandNumber == in.commandNumber);
  assert(out.replyState == in.replyState && out.replyLength == in.replyLength);
  assert(out.replyCrc == in.replyCrc && out.replyOffset == in.replyOffset);
  assert(out.chunkLength == MaxChunk && memcmp(out.chunk, in.chunk, MaxChunk) == 0);
  assert(out.recordCount == 2 && out.recordBytes == 10);
  assert(memcmp(out.records, in.records, 10) == 0);
}

static void every_bit_flip_rejected() {
  uint8_t buf[MaxPayload];
  const Poll p = samplePoll();
  size_t n = encode(p, buf);
  for (size_t i = 0; i < n * 8; i++) {
    buf[i / 8] ^= static_cast<uint8_t>(1u << (i % 8));
    Poll out;
    assert(decode(buf, n, out) != Reject::None);
    buf[i / 8] ^= static_cast<uint8_t>(1u << (i % 8));
  }
  const Answer a = sampleAnswer();
  n = encode(a, buf);
  for (size_t i = 0; i < n * 8; i++) {
    buf[i / 8] ^= static_cast<uint8_t>(1u << (i % 8));
    Answer out;
    assert(decode(buf, n, out) != Reject::None);
    buf[i / 8] ^= static_cast<uint8_t>(1u << (i % 8));
  }
}

static void every_truncation_rejected() {
  uint8_t buf[MaxPayload];
  const Poll p = samplePoll();
  size_t n = encode(p, buf);
  for (size_t k = 0; k < n; k++) {
    Poll out;
    assert(decode(buf, k, out) != Reject::None);
  }
  const Answer a = sampleAnswer();
  n = encode(a, buf);
  for (size_t k = 0; k < n; k++) {
    Answer out;
    assert(decode(buf, k, out) != Reject::None);
  }
}

static void wrong_version_and_kind() {
  uint8_t buf[MaxPayload];
  Poll p = samplePoll();
  size_t n = encode(p, buf);
  Poll po;
  Answer ao;
  assert(decode(buf, n, ao) == Reject::Kind);
  buf[0] = 2;
  reseal(buf, n);
  assert(decode(buf, n, po) == Reject::Version);
  Answer a = sampleAnswer();
  n = encode(a, buf);
  assert(decode(buf, n, po) == Reject::Kind);
  buf[0] = 2;
  reseal(buf, n);
  assert(decode(buf, n, ao) == Reject::Version);
  n = encode(a, buf);
  buf[1] = 9;
  reseal(buf, n);
  assert(decode(buf, n, ao) == Reject::Kind);
}

static void inner_lengths_bounded() {
  uint8_t buf[MaxPayload];
  Poll po;
  Answer ao;
  Poll p = samplePoll();
  p.commandLength = 10;
  size_t n = encode(p, buf);
  buf[PollFixed - 3] = 11;  // command length byte, one past the data present
  reseal(buf, n);
  assert(decode(buf, n, po) == Reject::Length);
  buf[PollFixed - 3] = static_cast<uint8_t>(MaxCommand + 1);
  reseal(buf, n);
  assert(decode(buf, n, po) == Reject::Length);

  Answer a = sampleAnswer();
  a.chunkLength = 4;
  n = encode(a, buf);
  const size_t chunkLenAt = 25;
  assert(buf[chunkLenAt] == 4);
  buf[chunkLenAt] = MaxChunk + 1;
  reseal(buf, n);
  assert(decode(buf, n, ao) == Reject::Length);
  buf[chunkLenAt] = 250;
  reseal(buf, n);
  assert(decode(buf, n, ao) == Reject::Length);

  n = encode(sampleAnswer(), buf);
  const size_t recAt = AnswerFixed - 3 + MaxChunk + 1;  // first record length byte
  assert(buf[recAt] == 3);
  buf[recAt] = 200;
  reseal(buf, n);
  assert(decode(buf, n, ao) == Reject::Length);
  n = encode(sampleAnswer(), buf);
  buf[recAt - 1] = 3;  // record count claims more records than present
  reseal(buf, n);
  assert(decode(buf, n, ao) == Reject::Length);

  n = encode(sampleAnswer(), buf);
  buf[18] = ReplyRejected + 1;  // reply state
  reseal(buf, n);
  assert(decode(buf, n, ao) == Reject::Length);
}

// An answer with sampleAnswer()'s header and the given chunk length (chunk bytes 1, 2, ...), record
// count and record bytes, then `trailing` extra bytes, sealed with a good check. Returns its length.
static size_t rawAnswer(uint8_t *buf, uint8_t chunkLength, uint8_t recordCount, const uint8_t *records,
                        size_t recordBytes, size_t trailing) {
  Answer a = sampleAnswer();
  a.chunkLength = 0;
  a.recordCount = 0;
  a.recordBytes = 0;
  const size_t fixed = encode(a, buf);
  assert(fixed == AnswerFixed);
  size_t at = AnswerFixed - 4;  // the chunk length byte
  buf[at++] = chunkLength;
  for (size_t i = 0; i < chunkLength; i++) buf[at++] = static_cast<uint8_t>(i + 1);
  buf[at++] = recordCount;
  for (size_t i = 0; i < recordBytes; i++) buf[at++] = records[i];
  for (size_t i = 0; i < trailing; i++) buf[at++] = 0x5A;
  at += 2;
  reseal(buf, at);
  return at;
}

static void null_and_oversize_rejected() {
  uint8_t buf[300];
  Poll po;
  Answer ao;
  size_t n = encode(samplePoll(), buf);
  assert(decode(buf, n, po) == Reject::None);
  assert(decode(nullptr, n, po) == Reject::Length);
  n = encode(sampleAnswer(), buf);
  assert(decode(buf, n, ao) == Reject::None);
  assert(decode(nullptr, n, ao) == Reject::Length);

  // One record filling the rest: 255 bytes in all is accepted, 256 (well formed otherwise) is not.
  uint8_t rec[140];
  memset(rec, 0x33, sizeof(rec));
  rec[0] = 129;
  n = rawAnswer(buf, MaxChunk, 1, rec, 130, 0);
  assert(n == MaxPayload);
  assert(decode(buf, n, ao) == Reject::None);
  rec[0] = 130;
  n = rawAnswer(buf, MaxChunk, 1, rec, 131, 0);
  assert(n == MaxPayload + 1);
  assert(decode(buf, n, ao) == Reject::Length);
}

static void poll_command_over_max_rejected_even_when_length_matches() {
  uint8_t buf[300];
  Poll po;
  size_t n = encode(samplePoll(), buf);  // command length 80
  assert(n == PollFixed + MaxCommand);
  assert(decode(buf, n, po) == Reject::None);
  buf[PollFixed - 3] = static_cast<uint8_t>(MaxCommand + 1);
  buf[n - 2] = 'z';  // the 81st command byte, where the check was
  n++;
  reseal(buf, n);
  assert(decode(buf, n, po) == Reject::Length);
}

static void poll_trailing_bytes_rejected() {
  uint8_t buf[300];
  Poll po;
  Poll p = samplePoll();
  p.commandLength = 10;
  size_t n = encode(p, buf);
  assert(decode(buf, n, po) == Reject::None);
  buf[n - 2] = 'z';  // one byte after the command, where the check was
  n++;
  reseal(buf, n);
  assert(decode(buf, n, po) == Reject::Length);
}

static void answer_trailing_bytes_rejected() {
  uint8_t buf[300];
  Answer ao;
  const uint8_t rec[3] = {2, 7, 8};
  size_t n = rawAnswer(buf, 4, 1, rec, 3, 0);
  assert(decode(buf, n, ao) == Reject::None);
  assert(ao.recordCount == 1 && ao.recordBytes == 3);
  n = rawAnswer(buf, 4, 1, rec, 3, 1);
  assert(decode(buf, n, ao) == Reject::Length);
}

// For this case the guard (`chunk plus the record count` in decode) is redundant: without it the
// check byte would be read as the record count and the record walk or the trailing-bytes check would
// still reject the answer. The test documents the intent. The guard's real job, stopping a chunk
// length that runs past the end of the payload from being read, is covered by
// chunk_past_payload_end_in_exact_buffer below.
static void chunk_needs_room_for_record_count() {
  uint8_t buf[300];
  Answer ao;
  size_t n = rawAnswer(buf, 4, 0, nullptr, 0, 0);
  assert(decode(buf, n, ao) == Reject::None);
  n--;  // drop the record count byte: the chunk runs right up to the check
  reseal(buf, n);
  assert(decode(buf, n, ao) == Reject::Length);
}

static void chunk_over_max_rejected_even_when_it_fits() {
  uint8_t buf[300];
  Answer ao;
  size_t n = rawAnswer(buf, MaxChunk, 0, nullptr, 0, 0);
  assert(decode(buf, n, ao) == Reject::None);
  n = rawAnswer(buf, MaxChunk + 1, 0, nullptr, 0, 0);
  assert(decode(buf, n, ao) == Reject::Length);
}

// Answers whose chunk length runs to or past the end of the payload, each in a buffer of exactly
// the packet's size, so a sanitizer sees any read beyond it.
static void chunk_past_payload_end_in_exact_buffer() {
  const uint8_t lengths[3] = {1, 2, MaxChunk};  // 1: the chunk ends at the check, no record count
  for (size_t i = 0; i < sizeof(lengths); i++) {
    uint8_t buf[300];
    size_t n = rawAnswer(buf, 0, 0, nullptr, 0, 0);
    assert(n == AnswerFixed);
    buf[AnswerFixed - 4] = lengths[i];  // claims chunk bytes the packet does not hold
    reseal(buf, n);
    uint8_t *p = static_cast<uint8_t *>(malloc(n));
    assert(p);
    memcpy(p, buf, n);
    Answer ao;
    assert(decode(p, n, ao) == Reject::Length);
    free(p);
  }
}

// Every reject path, header and inner, leaves the caller's struct exactly as it was.
static void rejected_decode_leaves_out_unchanged() {
  uint8_t buf[300];
  Poll po, poSentinel;
  memset(&poSentinel, 0xA5, sizeof(poSentinel));
  Answer ao, aoSentinel;
  memset(&aoSentinel, 0xA5, sizeof(aoSentinel));

  // Poll: bad check (header), command length over the maximum, trailing bytes (inner).
  size_t n = encode(samplePoll(), buf);
  buf[5] ^= 1;
  memcpy(&po, &poSentinel, sizeof(po));
  assert(decode(buf, n, po) == Reject::Check);
  assert(memcmp(&po, &poSentinel, sizeof(po)) == 0);
  n = encode(samplePoll(), buf);
  buf[PollFixed - 3] = static_cast<uint8_t>(MaxCommand + 1);
  buf[n - 2] = 'z';
  n++;
  reseal(buf, n);
  memcpy(&po, &poSentinel, sizeof(po));
  assert(decode(buf, n, po) == Reject::Length);
  assert(memcmp(&po, &poSentinel, sizeof(po)) == 0);
  Poll p = samplePoll();
  p.commandLength = 10;
  n = encode(p, buf);
  buf[n - 2] = 'z';
  n++;
  reseal(buf, n);
  memcpy(&po, &poSentinel, sizeof(po));
  assert(decode(buf, n, po) == Reject::Length);
  assert(memcmp(&po, &poSentinel, sizeof(po)) == 0);

  // Answer: bad check (header), bad reply state, chunk over the maximum, trailing bytes (inner).
  n = encode(sampleAnswer(), buf);
  buf[5] ^= 1;
  memcpy(&ao, &aoSentinel, sizeof(ao));
  assert(decode(buf, n, ao) == Reject::Check);
  assert(memcmp(&ao, &aoSentinel, sizeof(ao)) == 0);
  n = encode(sampleAnswer(), buf);
  buf[18] = ReplyRejected + 1;
  reseal(buf, n);
  memcpy(&ao, &aoSentinel, sizeof(ao));
  assert(decode(buf, n, ao) == Reject::Length);
  assert(memcmp(&ao, &aoSentinel, sizeof(ao)) == 0);
  n = rawAnswer(buf, MaxChunk + 1, 0, nullptr, 0, 0);
  memcpy(&ao, &aoSentinel, sizeof(ao));
  assert(decode(buf, n, ao) == Reject::Length);
  assert(memcmp(&ao, &aoSentinel, sizeof(ao)) == 0);
  const uint8_t rec[3] = {2, 7, 8};
  n = rawAnswer(buf, 4, 1, rec, 3, 1);
  memcpy(&ao, &aoSentinel, sizeof(ao));
  assert(decode(buf, n, ao) == Reject::Length);
  assert(memcmp(&ao, &aoSentinel, sizeof(ao)) == 0);

  // The same structs do change on an accepted decode.
  n = encode(samplePoll(), buf);
  assert(decode(buf, n, po) == Reject::None);
  assert(memcmp(&po, &poSentinel, sizeof(po)) != 0);
  n = encode(sampleAnswer(), buf);
  assert(decode(buf, n, ao) == Reject::None);
  assert(memcmp(&ao, &aoSentinel, sizeof(ao)) != 0);
}

static void encode_refuses_oversize() {
  uint8_t buf[MaxPayload];
  Answer a = sampleAnswer();
  a.recordBytes = MaxRecordBytes;  // 96 chunk + 226 record bytes + fixed is over 255
  a.recordCount = 1;
  a.records[0] = static_cast<uint8_t>(MaxRecordBytes - 1);
  assert(encode(a, buf) == 0);
  a.recordBytes = static_cast<uint8_t>(MaxPayload - AnswerFixed - MaxChunk);
  a.records[0] = static_cast<uint8_t>(a.recordBytes - 1);
  assert(encode(a, buf) == MaxPayload);
  a.recordBytes++;
  a.records[0]++;
  assert(encode(a, buf) == 0);
  a = sampleAnswer();
  a.recordCount = 0;
  a.recordBytes = 0;
  assert(encode(a, buf) == AnswerFixed + MaxChunk);
  a.chunkLength = MaxChunk + 1;  // fits the payload, but over the chunk limit
  assert(encode(a, buf) == 0);
  Poll p = samplePoll();
  p.commandLength = MaxCommand + 1;
  assert(encode(p, buf) == 0);
}

int main() {
  round_trip_poll();
  round_trip_answer();
  every_bit_flip_rejected();
  every_truncation_rejected();
  wrong_version_and_kind();
  inner_lengths_bounded();
  encode_refuses_oversize();
  null_and_oversize_rejected();
  poll_command_over_max_rejected_even_when_length_matches();
  poll_trailing_bytes_rejected();
  answer_trailing_bytes_rejected();
  chunk_needs_room_for_record_count();
  chunk_over_max_rejected_even_when_it_fits();
  chunk_past_payload_end_in_exact_buffer();
  rejected_decode_leaves_out_unchanged();
  printf("link_frame ok\n");
  return 0;
}
