#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../command_reply.h"

using namespace LinkFrame;

// The primary's answer for one chunk request, as PrimaryLink would build it.
static Answer answerFor(const ReplyStore &store, uint16_t offset) {
  Answer a;
  memset(&a, 0, sizeof(a));
  a.commandNumber = store.number();
  a.replyState = store.state();
  a.replyLength = store.length();
  a.replyCrc = store.crc();
  a.replyOffset = offset;
  a.chunkLength = store.chunk(offset, a.chunk);
  return a;
}

// Reads the whole reply through an assembler, chunk by chunk; returns the last result.
static ReplyAssembler::Result transfer(const ReplyStore &store, ReplyAssembler &as) {
  ReplyAssembler::Result r = ReplyAssembler::Result::Ignored;
  for (int i = 0; i < 100; i++) {
    r = as.accept(answerFor(store, as.nextOffset()));
    if (r != ReplyAssembler::Result::Progress) break;
  }
  return r;
}

static void empty_reply_is_done_length_0() {
  ReplyStore store;
  assert(store.state() == ReplyNone && store.number() == 0);
  store.begin(4, "set", 3);
  const uint32_t t = store.ticket();
  assert(t != 0);
  assert(store.state() == ReplyRunning && store.number() == 4);
  uint8_t out[MaxChunk];
  assert(store.chunk(0, out) == 0);  // nothing while running
  store.finish(t);
  assert(store.state() == ReplyDone && store.length() == 0 && store.crc() == 0);
  assert(store.chunk(0, out) == 0);

  ReplyAssembler as;
  as.begin(4);
  assert(as.nextOffset() == 0);
  assert(as.accept(answerFor(store, 0)) == ReplyAssembler::Result::Complete);
  assert(as.length() == 0 && strcmp(as.text(), "") == 0);
}

static void one_chunk() {
  ReplyStore store;
  store.begin(1, "status", 6);
  const uint32_t t = store.ticket();
  store.append(t, "light=off");
  store.append(t, "radar=live");
  store.finish(t);
  const char *want = "light=off\nradar=live\n";
  assert(store.length() == strlen(want));
  assert(store.crc() == RemoteFrame::crc16Kermit(reinterpret_cast<const uint8_t *>(want), strlen(want)));
  uint8_t out[MaxChunk];
  assert(store.chunk(0, out) == strlen(want) && memcmp(out, want, strlen(want)) == 0);
  assert(store.chunk(static_cast<uint16_t>(strlen(want)), out) == 0);  // at the end
  assert(store.chunk(5000, out) == 0);                                  // beyond it

  ReplyAssembler as;
  as.begin(1);
  assert(as.accept(answerFor(store, 0)) == ReplyAssembler::Result::Complete);
  assert(as.length() == strlen(want) && strcmp(as.text(), want) == 0);
}

static void multi_chunk() {
  char line[31];
  char want[301];
  ReplyStore store;
  store.begin(2, "radar read", 10);
  const uint32_t t = store.ticket();
  for (int i = 0; i < 10; i++) {  // ten lines of 29 characters plus '\n' = 300 bytes
    snprintf(line, sizeof(line), "line %02d abcdefghijklmnopqrstu", i);
    assert(strlen(line) == 29);
    store.append(t, line);
    memcpy(want + i * 30, line, 29);
    want[i * 30 + 29] = '\n';
  }
  want[300] = '\0';
  store.finish(t);
  assert(store.length() == 300);
  uint8_t out[MaxChunk];
  const uint16_t offsets[] = {0, 96, 192, 288};
  const uint8_t sizes[] = {96, 96, 96, 12};
  for (int i = 0; i < 4; i++) {
    assert(store.chunk(offsets[i], out) == sizes[i]);
    assert(memcmp(out, want + offsets[i], sizes[i]) == 0);
  }

  ReplyAssembler as;
  as.begin(2);
  for (int i = 0; i < 3; i++) {
    assert(as.nextOffset() == offsets[i]);
    assert(as.accept(answerFor(store, offsets[i])) == ReplyAssembler::Result::Progress);
  }
  assert(as.nextOffset() == 288);
  assert(as.accept(answerFor(store, 288)) == ReplyAssembler::Result::Complete);
  assert(as.length() == 300 && strcmp(as.text(), want) == 0);
}

static void too_large_becomes_one_error_line() {
  ReplyStore store;
  store.begin(3, "log", 3);
  const uint32_t t = store.ticket();
  char line[100];
  memset(line, 'x', 99);
  line[99] = '\0';
  for (int i = 0; i < 25; i++) store.append(t, line);  // 2500 bytes asked for
  store.finish(t);
  const char *want = "error reply too large\n";
  assert(store.state() == ReplyDone && store.length() == strlen(want));
  assert(store.crc() == RemoteFrame::crc16Kermit(reinterpret_cast<const uint8_t *>(want), strlen(want)));
  ReplyAssembler as;
  as.begin(3);
  assert(transfer(store, as) == ReplyAssembler::Result::Complete && strcmp(as.text(), want) == 0);

  // Exactly the capacity fits: 2048 bytes is not too large.
  ReplyStore full;
  full.begin(4, "log", 3);
  const uint32_t f = full.ticket();
  char big[ReplyStore::Capacity];
  memset(big, 'y', sizeof(big));
  big[ReplyStore::Capacity - 1] = '\0';  // 2047 characters plus '\n'
  full.append(f, big);
  full.finish(f);
  assert(full.length() == ReplyStore::Capacity);
  ReplyAssembler as2;
  as2.begin(4);
  assert(transfer(full, as2) == ReplyAssembler::Result::Complete && as2.length() == ReplyStore::Capacity);

  // One byte more overflows, even with a small line after it.
  ReplyStore over;
  over.begin(5, "log", 3);
  const uint32_t o = over.ticket();
  over.append(o, big);
  over.append(o, "");  // one more '\n'
  over.finish(o);
  assert(over.length() == strlen(want));
}

static void frozen_reply_never_changes() {
  ReplyStore store;
  store.begin(7, "status", 6);
  const uint32_t t = store.ticket();
  store.append(t, "one");
  store.finish(t);
  const uint16_t len = store.length(), crc = store.crc();
  store.append(t, "two");
  store.finish(t);
  assert(store.state() == ReplyDone && store.length() == len && store.crc() == crc);
  uint8_t out[MaxChunk];
  assert(store.chunk(0, out) == 4 && memcmp(out, "one\n", 4) == 0);
  assert(store.sameText("status", 6) && !store.sameText("statu", 5) && !store.sameText("statuS", 6));
}

static void late_append_cannot_alter_newer_reply() {
  // A is replaced by B; A's handler output then arrives.
  ReplyStore store;
  store.begin(1, "radar read", 10);
  const uint32_t a = store.ticket();
  store.begin(2, "status", 6);
  const uint32_t b = store.ticket();
  assert(a != b && store.number() == 2);
  store.append(a, "from A");
  store.finish(a);
  assert(store.state() == ReplyRunning && store.length() == 0);
  store.append(b, "from B");
  store.finish(b);
  assert(store.state() == ReplyDone && store.length() == 7);
  uint8_t out[MaxChunk];
  assert(store.chunk(0, out) == 7 && memcmp(out, "from B\n", 7) == 0);

  // Same command number again after the store was cleared (a new secondary session): the old
  // command's output still cannot reach the new reply.
  ReplyStore s2;
  s2.begin(1, "radar read", 10);
  const uint32_t old = s2.ticket();
  s2.clear();
  assert(s2.state() == ReplyNone && s2.number() == 0 && s2.ticket() == 0);
  s2.append(old, "stale");
  s2.finish(old);
  assert(s2.state() == ReplyNone);
  s2.begin(1, "radar read", 10);
  assert(s2.ticket() != old);
  s2.append(old, "stale");
  s2.finish(old);
  assert(s2.state() == ReplyRunning && s2.length() == 0);
  // Ticket 0 is never valid.
  s2.append(0, "zero");
  s2.finish(0);
  assert(s2.state() == ReplyRunning && s2.length() == 0);
}

static void assembler_checks_crc() {
  ReplyStore store;
  store.begin(9, "status", 6);
  const uint32_t t = store.ticket();
  for (int i = 0; i < 5; i++) store.append(t, "abcdefghijklmnopqrstuvwxyz0123456789");  // 185 bytes
  store.finish(t);
  ReplyAssembler as;
  as.begin(9);
  Answer a = answerFor(store, 0);
  assert(as.accept(a) == ReplyAssembler::Result::Progress);
  a = answerFor(store, 96);
  a.chunk[10] ^= 0x01;  // one altered byte
  assert(as.accept(a) == ReplyAssembler::Result::Damaged);

  // A changed length or CRC between chunks is damage.
  ReplyAssembler as2;
  as2.begin(9);
  assert(as2.accept(answerFor(store, 0)) == ReplyAssembler::Result::Progress);
  a = answerFor(store, 96);
  a.replyCrc ^= 1;
  assert(as2.accept(a) == ReplyAssembler::Result::Damaged);
  ReplyAssembler as3;
  as3.begin(9);
  assert(as3.accept(answerFor(store, 0)) == ReplyAssembler::Result::Progress);
  a = answerFor(store, 96);
  a.replyLength = static_cast<uint16_t>(a.replyLength + 1);
  assert(as3.accept(a) == ReplyAssembler::Result::Damaged);

  // A length over the buffer, or a chunk running past the stated length, is damage.
  ReplyAssembler as4;
  as4.begin(9);
  a = answerFor(store, 0);
  a.replyLength = ReplyStore::Capacity + 1;
  assert(as4.accept(a) == ReplyAssembler::Result::Damaged);
  ReplyAssembler as5;
  as5.begin(9);
  a = answerFor(store, 0);
  a.replyLength = 50;  // chunk is 96
  assert(as5.accept(a) == ReplyAssembler::Result::Damaged);

  // Unaltered, the same transfer completes.
  ReplyAssembler good;
  good.begin(9);
  assert(transfer(store, good) == ReplyAssembler::Result::Complete && good.length() == 185);
}

static void assembler_ignores_other_command_and_wrong_offset() {
  ReplyStore store;
  store.begin(5, "status", 6);
  const uint32_t t = store.ticket();
  for (int i = 0; i < 4; i++) store.append(t, "abcdefghijklmnopqrstuvwxyz0123456789");  // 148 bytes
  uint8_t out[MaxChunk];
  assert(store.chunk(0, out) == 0 && store.chunk(96, out) == 0);  // no bytes before the freeze
  ReplyAssembler as;
  as.begin(5);
  // Still running: ignored.
  assert(as.accept(answerFor(store, 0)) == ReplyAssembler::Result::Ignored);
  store.finish(t);

  // Another command's reply: ignored.
  Answer a = answerFor(store, 0);
  a.commandNumber = 6;
  assert(as.accept(a) == ReplyAssembler::Result::Ignored);
  assert(as.nextOffset() == 0);

  // Rejected or none: ignored.
  a = answerFor(store, 0);
  a.replyState = ReplyRejected;
  assert(as.accept(a) == ReplyAssembler::Result::Ignored);
  a.replyState = ReplyNone;
  assert(as.accept(a) == ReplyAssembler::Result::Ignored);

  // A chunk for an offset not asked for: ignored, nothing advances.
  assert(as.accept(answerFor(store, 96)) == ReplyAssembler::Result::Ignored);
  assert(as.nextOffset() == 0);
  assert(as.accept(answerFor(store, 0)) == ReplyAssembler::Result::Progress);
  assert(as.nextOffset() == 96);
  assert(as.accept(answerFor(store, 0)) == ReplyAssembler::Result::Ignored);  // repeat of the first chunk
  assert(as.nextOffset() == 96);
  assert(as.accept(answerFor(store, 96)) == ReplyAssembler::Result::Complete);
  assert(as.length() == 148);
  // After completion everything is ignored and the text stays.
  assert(as.accept(answerFor(store, 0)) == ReplyAssembler::Result::Ignored);
  assert(as.length() == 148 && strncmp(as.text(), "abcdef", 6) == 0);

  // begin() starts over.
  as.begin(5);
  assert(as.nextOffset() == 0 && as.length() == 0);
}

// Each case is accepted by the unaltered checks only if a guard is missing: a CRC that changes
// between chunks (the last one right), a chunk running past the stated length (CRC right for the
// stated bytes), a chunk over MaxChunk, and a chunk offered after completion.
static void assembler_rejects_inconsistent_chunks() {
  ReplyStore store;
  store.begin(9, "status", 6);
  const uint32_t t = store.ticket();
  for (int i = 0; i < 5; i++) store.append(t, "abcdefghijklmnopqrstuvwxyz0123456789");  // 185 bytes
  store.finish(t);

  ReplyAssembler as;
  as.begin(9);
  Answer a = answerFor(store, 0);
  a.replyCrc ^= 1;  // the first chunk states a different CRC from the rest
  assert(as.accept(a) == ReplyAssembler::Result::Progress);
  assert(as.accept(answerFor(store, 96)) == ReplyAssembler::Result::Damaged);

  ReplyAssembler as2;
  as2.begin(9);
  a = answerFor(store, 0);
  a.replyLength = 50;  // the 96-byte chunk runs past it, though the CRC is right for 50 bytes
  a.replyCrc = RemoteFrame::crc16Kermit(a.chunk, 50);
  assert(as2.accept(a) == ReplyAssembler::Result::Damaged);
  ReplyAssembler as2b;
  as2b.begin(9);
  a.chunkLength = 50;  // the same 50 bytes as a whole reply complete
  assert(as2b.accept(a) == ReplyAssembler::Result::Complete && as2b.length() == 50);

  ReplyAssembler as3;
  as3.begin(9);
  a = answerFor(store, 0);
  a.chunkLength = MaxChunk + 1;
  assert(as3.accept(a) == ReplyAssembler::Result::Damaged);

  ReplyAssembler as4;
  as4.begin(9);
  assert(transfer(store, as4) == ReplyAssembler::Result::Complete && as4.length() == 185);
  assert(as4.accept(answerFor(store, as4.nextOffset())) == ReplyAssembler::Result::Ignored);
  ReplyAssembler as5;
  as5.begin(9);
  a = answerFor(store, 0);
  a.chunk[0] ^= 1;
  assert(as5.accept(a) == ReplyAssembler::Result::Progress);
  assert(as5.accept(answerFor(store, 96)) == ReplyAssembler::Result::Damaged);
  assert(as5.accept(answerFor(store, as5.nextOffset())) == ReplyAssembler::Result::Ignored);
}

static void begin_clamps_command_text() {
  char text[200];
  memset(text, 'x', sizeof(text));
  ReplyStore store;
  store.begin(1, text, 150);
  assert(strlen(store.command()) == MaxCommand);
  assert(store.sameText(text, MaxCommand) && !store.sameText(text, 150));
}

int main() {
  empty_reply_is_done_length_0();
  one_chunk();
  multi_chunk();
  too_large_becomes_one_error_line();
  frozen_reply_never_changes();
  late_append_cannot_alter_newer_reply();
  assembler_checks_crc();
  assembler_ignores_other_command_and_wrong_offset();
  assembler_rejects_inconsistent_chunks();
  begin_clamps_command_text();
  printf("command_reply ok\n");
  return 0;
}
