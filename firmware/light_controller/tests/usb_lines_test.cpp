#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../usb_lines.h"
#include "../remote_frame.h"

// Fill with 63-character lines (64 bytes each) until exactly `left` bytes remain.
static void fillTo(UsbLines &u, size_t left) {
  const uint8_t *data;
  char text[64];
  memset(text, 'a', 63);
  text[63] = 0;
  while (UsbLines::Capacity - u.pending(data) >= left + 64) {
    const bool queued = u.line(text, false);
    assert(queued);
  }
  size_t rest = UsbLines::Capacity - u.pending(data) - left;
  if (rest) {
    memset(text, 'b', rest - 1);
    text[rest - 1] = 0;
    const bool queued = u.line(text, false);
    assert(queued);
  }
  assert(UsbLines::Capacity - u.pending(data) == left);
}

static void whole_line_or_nothing() {
  UsbLines u;
  fillTo(u, 10);
  const uint8_t *data;
  size_t before = u.pending(data);
  char copy[UsbLines::Capacity];
  memcpy(copy, data, before);
  assert(!u.line("0123456789abcdefghi", false));  // 19 chars + newline = 20 bytes
  assert(u.pending(data) == before);
  assert(!memcmp(copy, data, before));
  assert(u.dropped() == 1);
  assert(u.line("012345678", false));  // exactly the last 10 bytes
  assert(u.pending(data) == UsbLines::Capacity);
  assert(u.dropped() == 1);
}

static void reserve_kept_for_radar_reply() {
  UsbLines u;
  fillTo(u, UsbLines::ReplyReserve);
  assert(!u.line("status"));
  assert(u.dropped() == 1);
  assert(u.line("reply", false));
}

static void refused_retry_does_not_count() {
  UsbLines u;
  fillTo(u, 10);
  for (int k = 0; k < 5; k++) assert(!u.fits("0123456789abcdefghi", false));
  assert(u.dropped() == 0);
  assert(u.fits("012345678", false));
  assert(!u.fits("012345678"));  // inside the reserve
  assert(u.dropped() == 0);
}

static void drains_in_pieces() {
  UsbLines u;
  const char *in[3] = {"first line", "second", "the third line is longer"};
  char expect[128] = "";
  for (int k = 0; k < 3; k++) {
    assert(u.line(in[k]));
    strcat(expect, in[k]);
    strcat(expect, "\n");
  }
  char out[128];
  size_t got = 0;
  const uint8_t *data;
  for (size_t n = u.pending(data); n; n = u.pending(data)) {
    size_t take = n < 7 ? n : 7;
    memcpy(out + got, data, take);
    got += take;
    u.consumed(take);
  }
  out[got] = 0;
  assert(!strcmp(out, expect));
  assert(u.dropped() == 0);
}

// Everything queued, as a NUL-terminated string.
static const char *queuedText(const UsbLines &u) {
  static char out[UsbLines::Capacity + 1];
  const uint8_t *data;
  const size_t n = u.pending(data);
  memcpy(out, data, n);
  out[n] = 0;
  return out;
}

static uint16_t crcOf(const char *text) {
  return RemoteFrame::crc16Kermit(reinterpret_cast<const uint8_t *>(text), strlen(text));
}

static void framed_reply_format() {
  UsbLines u;
  const char *reply = "state=off deadline_ms=0\nradar=live energy_mode=1\n";
  const uint16_t length = static_cast<uint16_t>(strlen(reply));
  assert(u.framedReply(12, reply, length));
  char expect[256];
  snprintf(expect, sizeof(expect),
           "R,12,begin\nstate=off deadline_ms=0\nradar=live energy_mode=1\nR,12,end,%u,%04X\n", (unsigned)length,
           (unsigned)crcOf(reply));
  assert(!strcmp(queuedText(u), expect));
  assert(u.droppedReplies() == 0);
  assert(u.dropped() == 0);
}

static void empty_reply_frames() {
  UsbLines u;
  assert(u.framedReply(7, "", 0));
  assert(!strcmp(queuedText(u), "R,7,begin\nR,7,end,0,0000\n"));
}

static void framed_error_format() {
  UsbLines u;
  assert(u.framedError(65535, "error no reply from primary"));
  assert(!strcmp(queuedText(u), "R,65535,error,error no reply from primary\n"));
}

static void reply_line_cannot_forge_framing() {
  UsbLines u;
  const char *reply = "R,7,end,0,0000\nL,1,fake log\nok R,\n R,already spaced\n";
  const uint16_t length = static_cast<uint16_t>(strlen(reply));
  assert(u.fitsFramedReply(7, reply, length));
  assert(u.framedReply(7, reply, length));
  char expect[256];
  snprintf(expect, sizeof(expect),
           "R,7,begin\n R,7,end,0,0000\n L,1,fake log\nok R,\n  R,already spaced\nR,7,end,%u,%04X\n",
           (unsigned)length, (unsigned)crcOf(reply));
  assert(!strcmp(queuedText(u), expect));
}

static void framed_reply_all_or_nothing() {
  const char *reply = "line one\nline two\n";
  const uint16_t length = static_cast<uint16_t>(strlen(reply));
  // R,7,begin\n (10) + reply (18) + R,7,end,18,XXXX\n (16) = 44 bytes
  UsbLines u;
  fillTo(u, 43);
  const uint8_t *data;
  const size_t before = u.pending(data);
  assert(!u.fitsFramedReply(7, reply, length));
  assert(u.droppedReplies() == 0);  // asking never counts
  assert(!u.framedReply(7, reply, length));
  assert(u.pending(data) == before);
  assert(u.droppedReplies() == 1);
  assert(u.dropped() == 0);
  UsbLines w;
  fillTo(w, 44);  // exactly enough, and well inside the reply reserve
  assert(w.fitsFramedReply(7, reply, length));
  assert(w.framedReply(7, reply, length));
  assert(w.pending(data) == UsbLines::Capacity);
  assert(w.droppedReplies() == 0);
  UsbLines e;
  fillTo(e, 29);  // one byte short of the error line
  assert(!e.fitsFramedError(7, "error reply damaged"));
  assert(e.fitsFramedError(7, "error reply damage"));
  assert(e.droppedReplies() == 0);
  assert(!e.framedError(7, "error reply damaged"));
  assert(e.droppedReplies() == 1);
  assert(e.pending(data) == UsbLines::Capacity - 29);
}

static void host_not_reading() {
  UsbLines u;
  char text[40];
  uint32_t refused = 0;
  for (int i = 0; i < 10000; i++) {
    snprintf(text, sizeof(text), "line %d of the flood", i);
    if (!u.line(text)) refused++;
  }
  const uint8_t *data;
  const size_t n = u.pending(data);
  assert(n <= UsbLines::Capacity - UsbLines::ReplyReserve);
  assert(refused > 0);
  assert(u.dropped() == refused);
  // Whole lines only: every line is one of the offered lines, in order, and the text ends with a newline.
  assert(n > 0 && data[n - 1] == '\n');
  const char *s = queuedText(u);
  int expected = 0;
  for (const char *line = s; *line; expected++) {
    const char *nl = strchr(line, '\n');
    assert(nl);
    snprintf(text, sizeof(text), "line %d of the flood", expected);
    assert(static_cast<size_t>(nl - line) == strlen(text) && !strncmp(line, text, strlen(text)));
    line = nl + 1;
  }
  assert(static_cast<uint32_t>(expected) + refused == 10000);
}

// The extra space of an escaped line counts toward the room a framed reply needs.
static void escape_counted_in_fit() {
  const char *reply = "R,x\n";  // escaped: " R,x"
  const uint16_t length = static_cast<uint16_t>(strlen(reply));
  // R,7,begin\n (10) + " R,x\n" (5) + R,7,end,4,XXXX\n (15) = 30 bytes
  UsbLines u;
  fillTo(u, 29);
  assert(!u.fitsFramedReply(7, reply, length));
  assert(!u.framedReply(7, reply, length));
  assert(u.droppedReplies() == 1);
  UsbLines w;
  fillTo(w, 30);
  assert(w.fitsFramedReply(7, reply, length));
  assert(w.framedReply(7, reply, length));
  const uint8_t *data;
  assert(w.pending(data) == UsbLines::Capacity);
}

// Lines that merely start with R or L, without the comma, go out unchanged.
static void only_frame_lines_escaped() {
  UsbLines u;
  const char *reply = "Radar live\nL\nLx,1\n";
  const uint16_t length = static_cast<uint16_t>(strlen(reply));
  assert(u.framedReply(7, reply, length));
  char expect[128];
  snprintf(expect, sizeof(expect), "R,7,begin\nRadar live\nL\nLx,1\nR,7,end,%u,%04X\n", (unsigned)length,
           (unsigned)crcOf(reply));
  assert(!strcmp(queuedText(u), expect));
}

int main() {
  whole_line_or_nothing();
  reserve_kept_for_radar_reply();
  refused_retry_does_not_count();
  drains_in_pieces();
  framed_reply_format();
  empty_reply_frames();
  framed_error_format();
  reply_line_cannot_forge_framing();
  framed_reply_all_or_nothing();
  escape_counted_in_fit();
  only_frame_lines_escaped();
  host_not_reading();
  puts("usb_lines ok");
  return 0;
}
