#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../log_rows.h"

using namespace LogRows;

static const uint16_t SamplePeaks[RadarGateCount] = {65535, 30000, 3000, 2000, 500, 400, 401, 300,
                                                     299,   0,     1,    250,  250, 200, 7,   12345};

static LinkCounters sampleCounters() {
  LinkCounters c;
  memset(&c, 0, sizeof(c));
  c.accepted = 0x12345;  // low 16 bits travel
  c.answers = 700;
  c.rejected[static_cast<int>(LinkFrame::Reject::Length)] = 1;
  c.rejected[static_cast<int>(LinkFrame::Reject::Version)] = 2;
  c.rejected[static_cast<int>(LinkFrame::Reject::Kind)] = 3;
  c.rejected[static_cast<int>(LinkFrame::Reject::Check)] = 4;
  c.staleCounter = 5;
  c.retiredSession = 6;
  c.lastRssi = -67;
  return c;
}

static RadioStats sampleRadio() {
  RadioStats r;
  r.polls = 0x10000 + 10;  // low 16 bits travel
  r.crcRejects = 11;
  r.linkFaults = 12;
  return r;
}

// One valid row of every kind, from one maker.
static size_t everyKind(Row rows[9]) {
  RowMaker maker;
  size_t n = 0;
  rows[n++] = maker.sec(1000, true, 10, SamplePeaks);
  rows[n++] = maker.on(1001, 4, 812);
  rows[n++] = maker.off(1002);
  rows[n++] = maker.radar(1003, true);
  rows[n++] = maker.light(1004, static_cast<uint8_t>(LightState::Off), static_cast<uint8_t>(LightState::Bright), 0);
  rows[n++] = maker.link(1005, true);
  rows[n++] = maker.set(1006, "gate 5 600");
  rows[n++] = maker.stats(1007, sampleCounters(), 9, sampleRadio());
  rows[n++] = maker.boot(1008, 1, 0xA1B2C3D4, 2);
  return n;
}

static bool sameRow(const Row &a, const Row &b) {
  return a.kind == b.kind && a.counter == b.counter && a.uptimeMs == b.uptimeMs && a.fieldBytes == b.fieldBytes &&
         memcmp(a.fields, b.fields, a.fieldBytes) == 0;
}

static void record_round_trip() {
  Row rows[9];
  const size_t n = everyKind(rows);
  assert(n == 9);
  const uint8_t sizes[9] = {34, 3, 0, 1, 3, 1, 10, 26, 6};
  for (size_t i = 0; i < n; i++) {
    assert(rows[i].kind == i + 1);
    assert(rows[i].counter == i);
    assert(rows[i].fieldBytes == sizes[i]);
    uint8_t buf[MaxRecord];
    const size_t len = encode(rows[i], buf);
    assert(len == 8u + sizes[i]);
    Row back;
    memset(&back, 0xEE, sizeof(back));
    assert(decode(buf, len, back));
    assert(sameRow(rows[i], back));
  }
  // Byte layout of one record, little-endian.
  RowMaker maker;
  Row on = maker.on(0x04030201, 15, 0xBEEF);
  uint8_t buf[MaxRecord];
  assert(encode(on, buf) == 11);
  const uint8_t want[11] = {On, 0, 0, 0x01, 0x02, 0x03, 0x04, 3, 15, 0xEF, 0xBE};
  assert(memcmp(buf, want, sizeof(want)) == 0);
  // Stats fields: the low 16 bits of each counter (accepted, answers, the four rejections, stale,
  // queue_dropped, polls, crc_rejects, link_faults, retired), then the signal strength and a zero byte.
  const Row &stats = rows[7];
  const uint8_t wantStats[26] = {0x45, 0x23, 0xBC, 0x02, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 9, 0,
                                 10,   0,    11,   0,    12, 0, 6, 0, 0xBD, 0};
  assert(memcmp(stats.fields, wantStats, sizeof(wantStats)) == 0);
  // A set row of 41 characters keeps the first 40.
  Row longSet = maker.set(5, "0123456789012345678901234567890123456789X");
  assert(longSet.fieldBytes == 40 && longSet.fields[39] == '9');
  assert(encode(longSet, buf) == MaxRecord);
  Row back;
  assert(decode(buf, MaxRecord, back) && sameRow(longSet, back));
}

static void wrong_field_size_rejected() {
  Row rows[9];
  const size_t n = everyKind(rows);
  for (size_t i = 0; i < n; i++) {
    uint8_t buf[MaxRecord + 1];
    const size_t len = encode(rows[i], buf);
    // One byte more: the field count and the length agree but the count is wrong for the kind.
    if (rows[i].kind != Set || rows[i].fieldBytes < MaxFields) {
      uint8_t more[MaxRecord + 1];
      memcpy(more, buf, len);
      more[len] = 'x';
      more[7] = static_cast<uint8_t>(more[7] + 1);
      Row out;
      const bool ok = decode(more, len + 1, out);
      assert(ok == (rows[i].kind == Set));  // Set accepts 1 to 40
    }
    // One byte fewer.
    if (rows[i].fieldBytes > 0) {
      uint8_t fewer[MaxRecord];
      memcpy(fewer, buf, len - 1);
      fewer[7] = static_cast<uint8_t>(fewer[7] - 1);
      Row out;
      const bool ok = decode(fewer, len - 1, out);
      assert(ok == (rows[i].kind == Set && rows[i].fieldBytes > 1));
    }
    // A length that disagrees with the field count.
    Row out;
    assert(!decode(buf, len - 1, out));
    assert(!decode(buf, len + 1, out));
  }
  // Off with one field, Set with none and with 41.
  uint8_t off[9] = {Off, 0, 0, 0, 0, 0, 0, 1, 0};
  Row out;
  assert(!decode(off, 9, out));
  uint8_t setNone[8] = {Set, 0, 0, 0, 0, 0, 0, 0};
  assert(!decode(setNone, 8, out));
  uint8_t set41[8 + 41];
  memset(set41, 'a', sizeof(set41));
  set41[0] = Set;
  set41[7] = 41;
  assert(!decode(set41, sizeof(set41), out));
  assert(!decode(nullptr, 0, out));
  assert(!decode(set41, 7, out));
}

static void unknown_kind_rejected() {
  RowMaker maker;
  uint8_t buf[MaxRecord];
  const size_t len = encode(maker.off(1), buf);
  Row out;
  assert(decode(buf, len, out));
  const uint8_t bad[] = {0, 10, 11, 255};
  for (size_t i = 0; i < sizeof(bad); i++) {
    buf[0] = bad[i];
    assert(!decode(buf, len, out));
  }
}

static void field_values_out_of_range_rejected() {
  RowMaker maker;
  uint8_t buf[MaxRecord];
  Row out;
  size_t len;

  Row on = maker.on(1, 15, 100);
  len = encode(on, buf);
  assert(decode(buf, len, out));
  buf[8] = 16;
  assert(!decode(buf, len, out));

  Row light = maker.light(1, static_cast<uint8_t>(LightState::Paused), 0, 6);
  len = encode(light, buf);
  assert(decode(buf, len, out));
  buf[8] = static_cast<uint8_t>(LightState::Count);
  assert(!decode(buf, len, out));
  buf[8] = 0;
  buf[9] = static_cast<uint8_t>(LightState::Count);
  assert(!decode(buf, len, out));
  buf[9] = 0;
  buf[10] = 7;
  assert(!decode(buf, len, out));

  len = encode(maker.radar(1, true), buf);
  assert(decode(buf, len, out));
  buf[8] = 2;
  assert(!decode(buf, len, out));

  len = encode(maker.link(1, false), buf);
  assert(decode(buf, len, out));
  buf[8] = 2;
  assert(!decode(buf, len, out));

  len = encode(maker.boot(1, 2, 7, 0), buf);
  assert(decode(buf, len, out));
  buf[8] = 3;
  assert(!decode(buf, len, out));
  buf[8] = 0;
  assert(!decode(buf, len, out));
  buf[8] = 1;
  buf[13] = 3;
  assert(!decode(buf, len, out));

  len = encode(maker.sec(1, false, 0, SamplePeaks), buf);
  assert(decode(buf, len, out));
  buf[8] = 2;
  assert(!decode(buf, len, out));

  len = encode(maker.stats(1, sampleCounters(), 0, sampleRadio()), buf);
  assert(decode(buf, len, out));
  buf[len - 1] = 1;  // the zero pad
  assert(!decode(buf, len, out));

  len = encode(maker.set(1, "abc"), buf);
  assert(decode(buf, len, out));
  buf[9] = 0x7F;
  assert(!decode(buf, len, out));
  buf[9] = 0x1F;
  assert(!decode(buf, len, out));
}

static uint16_t textCrc(const char *text, size_t n) {
  return RemoteFrame::crc16Kermit(reinterpret_cast<const uint8_t *>(text), n);
}

// Checks the line is `<text>*XXXX` with XXXX the CRC of text.
static void checkLine(const char *line, size_t len, const char *text) {
  const size_t n = strlen(text);
  assert(len == n + 5 && strlen(line) == len);
  assert(memcmp(line, text, n) == 0 && line[n] == '*');
  char hex[5];
  const uint16_t crc = textCrc(text, n);
  static const char digits[] = "0123456789ABCDEF";
  for (int i = 0; i < 4; i++) hex[i] = digits[(crc >> (12 - 4 * i)) & 0xF];
  hex[4] = '\0';
  assert(strcmp(line + n + 1, hex) == 0);
}

static void line_format_and_check() {
  RowMaker maker;
  for (int i = 0; i < 41; i++) maker.off(0);  // counter 41 next
  char line[MaxLine];
  Row sec = maker.sec(123456, true, 10, SamplePeaks);
  size_t len = formatLine('S', sec, line);
  checkLine(line, len,
            "L,S,41,123456,sec,1,10,65535,30000,3000,2000,500,400,401,300,299,0,1,250,250,200,7,12345");
  Row light = maker.light(4294967295u, static_cast<uint8_t>(LightState::ShuttingDownThenJp),
                          static_cast<uint8_t>(LightState::LockoutWait), 4);
  len = formatLine('P', light, line);
  checkLine(line, len, "L,P,42,4294967295,light,shutting-down-then-jp,lockout-wait,BypassToExtended");

  Row rows[9];
  everyKind(rows);
  const char *const texts[9] = {
      "L,P,0,1000,sec,1,10,65535,30000,3000,2000,500,400,401,300,299,0,1,250,250,200,7,12345",
      "L,P,1,1001,on,4,812",
      "L,P,2,1002,off",
      "L,P,3,1003,radar,live",
      "L,P,4,1004,light,off,bright,tick",
      "L,P,5,1005,link,up",
      "L,P,6,1006,set,gate 5 600",
      "L,P,7,1007,stats,9029,700,1,2,3,4,5,9,-67,10,11,12,6",
      "L,P,8,1008,boot,primary,A1B2C3D4,saved",
  };
  for (size_t i = 0; i < 9; i++) {
    len = formatLine('P', rows[i], line);
    checkLine(line, len, texts[i]);
  }
  Row stale = maker.radar(7, false), lost = maker.link(8, false);
  Row boot2 = maker.boot(9, 2, 0x0000BEEF, 0), boot3 = maker.boot(9, 2, 1, 1);
  checkLine(line, formatLine('S', stale, line), "L,S,43,7,radar,stale");
  checkLine(line, formatLine('S', lost, line), "L,S,44,8,link,lost");
  checkLine(line, formatLine('S', boot2, line), "L,S,45,9,boot,secondary,0000BEEF,defaults");
  checkLine(line, formatLine('S', boot3, line), "L,S,46,9,boot,secondary,00000001,overrides");
  // Anchored to a CRC computed outside this code.
  Row off = RowMaker().off(1234);
  off.counter = 5;
  assert(formatLine('S', off, line) == 19 && strcmp(line, "L,S,5,1234,off*9E52") == 0);
}

static void worst_case_line_fits() {
  RowMaker maker;
  for (uint32_t i = 0; i < 65535; i++) maker.off(0);
  uint16_t peaks[RadarGateCount];
  for (size_t g = 0; g < RadarGateCount; g++) peaks[g] = 65535;
  char line[MaxLine];
  memset(line, 0x55, sizeof(line));
  Row sec = maker.sec(4294967295u, true, 255, peaks);
  assert(sec.counter == 65535);
  const size_t len = formatLine('P', sec, line);
  assert(len > 0 && len < MaxLine && line[len] == '\0');
  assert(strncmp(line, "L,P,65535,4294967295,sec,1,255,65535,", 37) == 0);
  Row set = maker.set(4294967295u, "0123456789012345678901234567890123456789");
  assert(set.counter == 0 && set.fieldBytes == 40);
  set.counter = 65535;
  const size_t setLen = formatLine('P', set, line);
  assert(setLen > 0 && setLen < MaxLine && line[setLen] == '\0');
  LinkCounters c;
  memset(&c, 0xFF, sizeof(c));
  c.lastRssi = -128;
  RadioStats radio;
  memset(&radio, 0xFF, sizeof(radio));
  Row stats = maker.stats(4294967295u, c, 65535, radio);
  stats.counter = 65535;
  const size_t statsLen = formatLine('P', stats, line);
  assert(statsLen > 0 && statsLen < MaxLine && line[statsLen] == '\0');
  assert(strncmp(line,
                 "L,P,65535,4294967295,stats,65535,65535,65535,65535,65535,65535,65535,65535,-128,"
                 "65535,65535,65535,65535*",
                 statsLen - 4) == 0);
}

static void format_refuses_invalid_row() {
  RowMaker maker;
  char line[MaxLine];
  Row row = maker.on(1, 2, 3);
  row.kind = 0;
  memset(line, 'z', sizeof(line));
  assert(formatLine('P', row, line) == 0 && line[0] == 'z');
  row.kind = 10;
  assert(formatLine('P', row, line) == 0 && line[0] == 'z');
  row = maker.on(1, 2, 3);
  row.fieldBytes = 4;
  assert(formatLine('P', row, line) == 0 && line[0] == 'z');
  row = maker.sec(1, true, 1, SamplePeaks);
  row.fieldBytes = 33;
  assert(formatLine('P', row, line) == 0 && line[0] == 'z');
  row = maker.light(1, 0, static_cast<uint8_t>(LightState::Count), 0);
  assert(formatLine('P', row, line) == 0 && line[0] == 'z');
  row = maker.set(1, "abc");
  row.fieldBytes = 0;
  assert(formatLine('P', row, line) == 0 && line[0] == 'z');
  row = maker.off(1);
  assert(formatLine('X', row, line) == 0 && line[0] == 'z');
}

static void set_text_sanitised() {
  RowMaker maker;
  char line[MaxLine];
  Row row = maker.set(5, "a,b*c,,d");
  const size_t len = formatLine('S', row, line);
  checkLine(line, len, "L,S,0,5,set,a b c  d");
}

static void name_lookups_round_trip() {
  for (uint8_t s = 0; s < static_cast<uint8_t>(LightState::Count); s++) {
    uint8_t back = 0xFF;
    assert(lightStateCode(lightStateName(static_cast<LightState>(s)), back));
    assert(back == s);
  }
  // Every cause the control loop passes, and their codes.
  const char *const causes[7] = {"tick", "manual", "JpPressed", "BypassToNormal", "BypassToExtended", "SequenceDone",
                                 "Resume"};
  for (uint8_t i = 0; i < 7; i++) {
    uint8_t code = 0xFF;
    assert(causeCode(causes[i], code));
    assert(code == i);
  }
  uint8_t x = 9;
  assert(!lightStateCode("", x) && !lightStateCode("Off", x) && !lightStateCode("offf", x) &&
         !lightStateCode(nullptr, x));
  assert(!causeCode("", x) && !causeCode("Tick", x) && !causeCode(nullptr, x));
  assert(x == 9);
}

static RadarReport energyReport(uint16_t base) {
  RadarReport r;
  r.hasEnergy = true;
  for (size_t g = 0; g < RadarGateCount; g++) r.energy[g] = static_cast<uint16_t>(base + g);
  return r;
}

static void second_peaks() {
  SecondAggregator agg;
  assert(!agg.due(0));
  // Ten frames; the peak is in the middle, not the last.
  const uint16_t bases[10] = {10, 20, 30, 900, 40, 50, 60, 70, 80, 5};
  for (int i = 0; i < 10; i++) agg.frame(energyReport(bases[i]));
  RadarReport simple;  // no energy: not counted
  simple.hasPresence = true;
  agg.frame(simple);
  assert(!agg.due(999));
  assert(agg.due(1000));
  uint8_t frames = 0;
  uint16_t peaks[RadarGateCount];
  agg.take(frames, peaks);
  assert(frames == 10);
  for (size_t g = 0; g < RadarGateCount; g++) assert(peaks[g] == 900 + g);
  // A second with no frames.
  assert(!agg.due(1999));
  assert(agg.due(2000));
  agg.take(frames, peaks);
  assert(frames == 0);
  for (size_t g = 0; g < RadarGateCount; g++) assert(peaks[g] == 0);
  // Frames saturate at 255.
  for (int i = 0; i < 300; i++) agg.frame(energyReport(1));
  agg.take(frames, peaks);
  assert(frames == 255);
}

static void aggregator_first_call_starts_clock() {
  SecondAggregator agg;
  assert(!agg.due(5000));  // starts the clock, whatever the time
  assert(!agg.due(5999));
  assert(agg.due(6000));
  assert(!agg.due(6000));
  assert(!agg.due(6999));
  assert(agg.due(7500));  // late by 500: the next is 1000 after this one
  assert(!agg.due(8499));
  assert(agg.due(8500));
}

static void aggregator_across_rollover() {
  SecondAggregator agg;
  assert(!agg.due(0xFFFFFE00u));
  assert(!agg.due(0xFFFFFFFFu));
  assert(!agg.due(0x000001E7u));  // 999 ms later
  assert(agg.due(0x000001E8u));   // 1000 ms later
  assert(!agg.due(0x000005CFu));
  assert(agg.due(0x000005D0u));
}

static void queue_drops_oldest() {
  RowQueue q;
  RowMaker maker;
  assert(q.size() == 0 && q.dropped() == 0);
  Row out;
  assert(!q.pop(out) && !q.peekAt(0, out));
  for (int i = 0; i < 17; i++) q.push(maker.off(static_cast<uint32_t>(i)));
  assert(q.dropped() == 1);
  assert(q.peekAt(0, out) && out.counter == 1);
  assert(q.peekAt(0, out) && out.counter == 1);  // peek leaves it
  for (uint16_t i = 1; i <= 16; i++) {
    assert(q.size() != 0);
    assert(q.pop(out) && out.counter == i);
  }
  assert(q.size() == 0 && !q.pop(out));
  // Wraps around its storage.
  for (int round = 0; round < 3; round++) {
    for (int i = 0; i < 10; i++) q.push(maker.off(0));
    for (int i = 0; i < 10; i++) assert(q.pop(out));
  }
  assert(q.dropped() == 1);
}

static void counter_wraps_at_16_bits() {
  RowMaker maker;
  Row r;
  for (uint32_t i = 0; i < 65536; i++) {
    r = maker.radar(0, true);
    assert(r.counter == static_cast<uint16_t>(i));
  }
  assert(r.counter == 65535);
  assert(maker.off(0).counter == 0);
  assert(maker.on(0, 1, 1).counter == 1);  // one counter across all kinds
}

// Collects the rows a RowSchedule emits.
static Row emitted[64];
static size_t emittedCount;
static void collect(const Row &row) {
  assert(emittedCount < 64);
  emitted[emittedCount++] = row;
}

struct ScheduleRig {
  RowSchedule schedule;
  RowMaker maker;
  LinkCounters counters;
  RadioStats radio;
  bool present, live;
  ScheduleRig() : present(false), live(false) {
    memset(&counters, 0, sizeof(counters));
    memset(&radio, 0, sizeof(radio));
    emittedCount = 0;
  }
  // One pass; returns how many rows it emitted.
  size_t pass(uint32_t now, uint16_t dropped = 0) {
    const size_t before = emittedCount;
    schedule.pass(now, present, live, 7, 4321, counters, dropped, radio, maker, collect);
    return emittedCount - before;
  }
  const Row &last() const { return emitted[emittedCount - 1]; }
};

static void schedule_sec_every_second() {
  ScheduleRig rig;
  assert(rig.pass(100) == 0);  // starts the second
  rig.schedule.frame(energyReport(40));
  rig.schedule.frame(energyReport(400));
  rig.schedule.frame(energyReport(4));
  assert(rig.pass(1099) == 0);
  assert(rig.pass(1100) == 1);
  Row r = rig.last();
  assert(r.kind == Sec && r.uptimeMs == 1100 && r.fields[0] == 0 && r.fields[1] == 3);
  assert(r.fields[2] == 144 && r.fields[3] == 1);  // gate 0 peak 400
  rig.present = true;
  for (uint32_t t = 1101; t < 2100; t++) {
    const size_t n = rig.pass(t);
    assert(t != 1101 ? n == 0 : n == 1);  // the on row
  }
  assert(rig.pass(2100) == 1);
  r = rig.last();
  assert(r.kind == Sec && r.fields[0] == 1 && r.fields[1] == 0 && r.fields[2] == 0);
}

static void schedule_on_off_on_change() {
  ScheduleRig rig;
  assert(rig.pass(0) == 0);
  for (uint32_t t = 1; t < 500; t++) assert(rig.pass(t) == 0 || rig.last().kind == Sec);
  emittedCount = 0;
  rig.present = true;
  assert(rig.pass(500) == 1);
  assert(rig.last().kind == On && rig.last().fields[0] == 7 && rig.last().fields[1] == 0xE1 &&
         rig.last().fields[2] == 0x10);
  for (uint32_t t = 501; t < 990; t++) assert(rig.pass(t) == 0);  // no row while unchanged
  rig.present = false;
  assert(rig.pass(990) == 1 && rig.last().kind == Off);
  assert(rig.pass(991) == 0 && rig.pass(992) == 0);
  rig.present = true;
  assert(rig.pass(993) == 1 && rig.last().kind == On);
}

static void schedule_radar_on_change() {
  ScheduleRig rig;
  assert(rig.pass(0) == 0);
  rig.live = true;
  assert(rig.pass(1) == 1 && rig.last().kind == Radar && rig.last().fields[0] == 1);
  for (uint32_t t = 2; t < 900; t++) assert(rig.pass(t) == 0);
  rig.live = false;
  assert(rig.pass(900) == 1 && rig.last().kind == Radar && rig.last().fields[0] == 0);
  assert(rig.pass(901) == 0);
}

static void schedule_stats_every_60s() {
  ScheduleRig rig;
  rig.counters.accepted = 12;
  rig.radio.polls = 13;
  assert(rig.pass(5) == 0);  // the first pass starts the clock
  for (uint32_t t = 6; t <= 60004; t += 1) {
    emittedCount = 0;
    rig.pass(t, 3);
    for (size_t i = 0; i < emittedCount; i++) assert(emitted[i].kind != Stats);
  }
  emittedCount = 0;
  assert(rig.pass(60005, 3) == 2);  // sec is due on the same pass; stats comes after it
  const Row &r = rig.last();
  assert(r.kind == Stats && r.uptimeMs == 60005 && r.fields[0] == 12 && r.fields[14] == 3 && r.fields[16] == 13);
  for (uint32_t t = 60006; t < 120005; t += 10) {
    emittedCount = 0;
    rig.pass(t);
    for (size_t i = 0; i < emittedCount; i++) assert(emitted[i].kind != Stats);
  }
  emittedCount = 0;
  rig.pass(120005);
  assert(rig.last().kind == Stats);
}

static void schedule_startup_rows() {
  // Absent with the radar stale: nothing at start.
  {
    ScheduleRig rig;
    assert(rig.pass(0) == 0);
  }
  // Present and live at start: one on and one radar live, in that order.
  {
    ScheduleRig rig;
    rig.present = rig.live = true;
    assert(rig.pass(0) == 2);
    assert(emitted[0].kind == On && emitted[1].kind == Radar && emitted[1].fields[0] == 1);
    assert(rig.pass(1) == 0);
  }
  // Live but absent: only the radar row.
  {
    ScheduleRig rig;
    rig.live = true;
    assert(rig.pass(0) == 1 && emitted[0].kind == Radar);
  }
}

static void schedule_across_rollover() {
  ScheduleRig rig;
  const uint32_t start = 0xFFFFFC00u;  // 1024 ms before the wrap
  assert(rig.pass(start) == 0);
  size_t secs = 0, stats = 0;
  for (uint32_t i = 1; i <= 61000; i++) {
    const uint32_t t = start + i;
    const size_t before = emittedCount;
    rig.pass(t);
    for (size_t k = before; k < emittedCount; k++) {
      if (emitted[k].kind == Sec) {
        secs++;
        assert(i % 1000 == 0);
      }
      if (emitted[k].kind == Stats) {
        stats++;
        assert(i == 60000);
      }
    }
    emittedCount = 0;
  }
  assert(secs == 61 && stats == 1);
}

// A control or non-ASCII character in set text becomes a space when the row is made, so the row
// stays valid and is logged.
static void set_text_unprintable_becomes_space() {
  RowMaker maker;
  Row row = maker.set(5, "a\tb\x7f" "c\xe9");
  assert(row.fieldBytes == 6 && memcmp(row.fields, "a b c ", 6) == 0);
  uint8_t buf[MaxRecord];
  assert(encode(row, buf) == 14);
  char line[MaxLine];
  checkLine(line, formatLine('S', row, line), "L,S,0,5,set,a b c ");
}

// A record that fails a check leaves the caller's row exactly as it was.
static void rejected_decode_leaves_out_unchanged() {
  RowMaker maker;
  uint8_t buf[MaxRecord];
  const size_t len = encode(maker.radar(7, true), buf);
  Row out, sentinel;
  memset(&sentinel, 0xA5, sizeof(sentinel));
  memcpy(&out, &sentinel, sizeof(out));
  buf[8] = 2;  // flag out of range
  assert(!decode(buf, len, out));
  assert(memcmp(&out, &sentinel, sizeof(out)) == 0);
  buf[8] = 1;
  assert(decode(buf, len, out));
  assert(memcmp(&out, &sentinel, sizeof(out)) != 0 && out.kind == Radar && out.fields[0] == 1);
}

// A record whose field count is far beyond MaxFields is refused before anything is copied: without
// the length guard, decode would copy 200 bytes into the 40-byte Row::fields.
static void oversize_record_rejected() {
  uint8_t big[208];
  memset(big, 'a', sizeof(big));
  big[0] = Set;
  big[7] = 200;
  Row out, sentinel;
  memset(&sentinel, 0x5A, sizeof(sentinel));
  memcpy(&out, &sentinel, sizeof(out));
  assert(!decode(big, sizeof(big), out));
  assert(memcmp(&out, &sentinel, sizeof(out)) == 0);
}

// Records shorter than the 8-byte header, in buffers of exactly that size (so a sanitizer sees any
// read past the end, such as of the field-count byte).
static void short_record_in_exact_buffer() {
  for (size_t n = 1; n < 8; n++) {
    uint8_t *p = static_cast<uint8_t *>(malloc(n));
    assert(p);
    memset(p, 0, n);
    p[0] = Off;
    Row out;
    assert(!decode(p, n, out));
    free(p);
  }
  // A whole record in an exact buffer still decodes.
  RowMaker maker;
  uint8_t buf[MaxRecord];
  const size_t len = encode(maker.stats(1, sampleCounters(), 2, sampleRadio()), buf);
  uint8_t *p = static_cast<uint8_t *>(malloc(len));
  assert(p);
  memcpy(p, buf, len);
  Row out;
  assert(decode(p, len, out) && out.kind == Stats);
  free(p);
}

int main() {
  oversize_record_rejected();
  short_record_in_exact_buffer();
  record_round_trip();
  wrong_field_size_rejected();
  unknown_kind_rejected();
  field_values_out_of_range_rejected();
  line_format_and_check();
  worst_case_line_fits();
  format_refuses_invalid_row();
  set_text_sanitised();
  set_text_unprintable_becomes_space();
  rejected_decode_leaves_out_unchanged();
  name_lookups_round_trip();
  second_peaks();
  aggregator_first_call_starts_clock();
  aggregator_across_rollover();
  queue_drops_oldest();
  counter_wraps_at_16_bits();
  schedule_sec_every_second();
  schedule_on_off_on_change();
  schedule_radar_on_change();
  schedule_stats_every_60s();
  schedule_startup_rows();
  schedule_across_rollover();
  printf("log_rows ok\n");
  return 0;
}
