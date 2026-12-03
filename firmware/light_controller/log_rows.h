#pragma once
// Log rows: the per-second radar summary and the events both boards record. Pure: no hardware,
// no clock of its own (the caller passes millis()).
//
// A row travels from the primary to the secondary as a binary record inside an answer:
//   kind (1), counter (2), uptime ms (4), field byte count (1), then the fields, little-endian.
// The secondary checks each record (decode) and prints it, as it prints its own rows, as one
// text line: L,<unit>,<counter>,<uptime_ms>,<kind>[,<field>...]*<CRC> where CRC is
// CRC-16/KERMIT of every character before the '*', in four uppercase hex digits.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radar.h>

#include "light_machine.h"
#include "link_frame.h"

namespace LogRows {

enum Kind : uint8_t { Sec = 1, On, Off, Radar, Light, Link, Set, Stats, Boot };
constexpr size_t MaxFields = 40, MaxRecord = 8 + MaxFields, MaxLine = 200;
constexpr size_t SecFields = 2 + 2 * RadarGateCount;
constexpr size_t StatsCounters = 12, StatsFields = 2 * StatsCounters + 2;  // 12 u16, rssi, zero pad
constexpr uint8_t CauseCount = 7;
constexpr uint8_t RolePrimary = 1, RoleSecondary = 2;

// Radio-side link counters for the stats row, besides LinkCounters. polls is 0 on the primary.
struct RadioStats {
  uint32_t polls, crcRejects, linkFaults;
};

struct Row {
  uint8_t kind;
  uint16_t counter;
  uint32_t uptimeMs;
  uint8_t fieldBytes;
  uint8_t fields[MaxFields];
};

namespace detail {

inline uint16_t u16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
inline uint32_t u32(const uint8_t *p) { return u16(p) | (static_cast<uint32_t>(u16(p + 2)) << 16); }
inline void put16(uint8_t *p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v & 0xFF);
  p[1] = static_cast<uint8_t>(v >> 8);
}
inline void put32(uint8_t *p, uint32_t v) {
  put16(p, static_cast<uint16_t>(v & 0xFFFF));
  put16(p + 2, static_cast<uint16_t>(v >> 16));
}

inline const char *kindName(uint8_t kind) {
  switch (kind) {
    case Sec: return "sec";
    case On: return "on";
    case Off: return "off";
    case Radar: return "radar";
    case Light: return "light";
    case Link: return "link";
    case Set: return "set";
    case Stats: return "stats";
    case Boot: return "boot";
  }
  return nullptr;
}

// The light-change causes, in code order. The names are those ControlLoop's log callback passes.
inline const char *causeName(uint8_t code) {
  static const char *const names[CauseCount] = {"tick",          "manual",       "JpPressed", "BypassToNormal",
                                                "BypassToExtended", "SequenceDone", "Resume"};
  return code < CauseCount ? names[code] : nullptr;
}

inline const char *sourceName(uint8_t source) {
  static const char *const names[3] = {"defaults", "overrides", "saved"};
  return source < 3 ? names[source] : nullptr;
}

// The exact field byte count, field ranges and text rule for the row's kind.
inline bool valid(const Row &row) {
  const uint8_t n = row.fieldBytes;
  const uint8_t *f = row.fields;
  switch (row.kind) {
    case Sec: return n == SecFields && f[0] <= 1;
    case On: return n == 3 && f[0] < RadarGateCount;
    case Off: return n == 0;
    case Radar:
    case Link: return n == 1 && f[0] <= 1;
    case Light:
      return n == 3 && f[0] < static_cast<uint8_t>(LightState::Count) &&
             f[1] < static_cast<uint8_t>(LightState::Count) && f[2] < CauseCount;
    case Set:
      if (n < 1 || n > MaxFields) return false;
      for (uint8_t i = 0; i < n; i++)
        if (f[i] < 0x20 || f[i] > 0x7E) return false;
      return true;
    case Stats: return n == StatsFields && f[StatsFields - 1] == 0;
    case Boot: return n == 6 && (f[0] == RolePrimary || f[0] == RoleSecondary) && f[5] < 3;
  }
  return false;
}

// Appends text to a line, refusing to pass `limit` characters.
struct LineWriter {
  char *out;
  size_t at, limit;
  bool full;
  void ch(char c) {
    if (at >= limit) full = true;
    else out[at++] = c;
  }
  void text(const char *s) {
    while (*s) ch(*s++);
  }
  void decimal(uint32_t v) {
    char digits[10];
    size_t n = 0;
    do {
      digits[n++] = static_cast<char>('0' + v % 10);
      v /= 10;
    } while (v);
    while (n) ch(digits[--n]);
  }
  void signedDecimal(int32_t v) {
    if (v < 0) {
      ch('-');
      decimal(static_cast<uint32_t>(-(v + 1)) + 1u);
    } else decimal(static_cast<uint32_t>(v));
  }
  void hex(uint32_t v, int digits) {
    static const char hexDigits[] = "0123456789ABCDEF";
    for (int shift = 4 * (digits - 1); shift >= 0; shift -= 4) ch(hexDigits[(v >> shift) & 0xF]);
  }
  void field() { ch(','); }
};

}  // namespace detail

// Writes the record; 0 (nothing written) for a row whose kind or fields are not valid.
inline size_t encode(const Row &row, uint8_t out[MaxRecord]) {
  if (!detail::valid(row)) return 0;
  out[0] = row.kind;
  detail::put16(out + 1, row.counter);
  detail::put32(out + 3, row.uptimeMs);
  out[7] = row.fieldBytes;
  memcpy(out + 8, row.fields, row.fieldBytes);
  return 8 + static_cast<size_t>(row.fieldBytes);
}

// Accepts a record only if its length is exactly 8 plus its field count, its kind is known, the
// field count is exactly right for the kind and every field value is in range. out is unchanged
// otherwise.
inline bool decode(const uint8_t *data, size_t length, Row &out) {
  if (data == nullptr || length < 8 || length > MaxRecord) return false;
  if (length != 8 + static_cast<size_t>(data[7])) return false;
  Row row;
  memset(&row, 0, sizeof(row));
  row.kind = data[0];
  row.counter = detail::u16(data + 1);
  row.uptimeMs = detail::u32(data + 3);
  row.fieldBytes = data[7];
  memcpy(row.fields, data + 8, row.fieldBytes);
  if (!detail::valid(row)) return false;
  out = row;
  return true;
}

// Formats the row as one text line (NUL-terminated) for unit 'P' or 'S' and returns its length.
// For a row that is not valid (or a unit other than P or S) it returns 0 and writes nothing. If a
// valid row ever did not fit MaxLine (none can) it would return 0 with out holding an empty string,
// never a partial line.
inline size_t formatLine(char unit, const Row &row, char out[MaxLine]) {
  if ((unit != 'P' && unit != 'S') || !detail::valid(row)) return 0;
  detail::LineWriter w = {out, 0, MaxLine - 6, false};  // room left for "*XXXX" and the NUL
  const uint8_t *f = row.fields;
  w.text("L,");
  w.ch(unit);
  w.field();
  w.decimal(row.counter);
  w.field();
  w.decimal(row.uptimeMs);
  w.field();
  w.text(detail::kindName(row.kind));
  switch (row.kind) {
    case Sec:
      w.field();
      w.decimal(f[0]);
      w.field();
      w.decimal(f[1]);
      for (size_t g = 0; g < RadarGateCount; g++) {
        w.field();
        w.decimal(detail::u16(f + 2 + 2 * g));
      }
      break;
    case On:
      w.field();
      w.decimal(f[0]);
      w.field();
      w.decimal(detail::u16(f + 1));
      break;
    case Off: break;
    case Radar:
      w.field();
      w.text(f[0] ? "live" : "stale");
      break;
    case Link:
      w.field();
      w.text(f[0] ? "up" : "lost");
      break;
    case Light:
      w.field();
      w.text(lightStateName(static_cast<LightState>(f[0])));
      w.field();
      w.text(lightStateName(static_cast<LightState>(f[1])));
      w.field();
      w.text(detail::causeName(f[2]));
      break;
    case Set:
      w.field();
      for (uint8_t i = 0; i < row.fieldBytes; i++) w.ch(f[i] == ',' || f[i] == '*' ? ' ' : static_cast<char>(f[i]));
      break;
    case Stats:
      // The first eight counters, the signal strength, then polls, crc_rejects, link_faults, retired.
      for (size_t i = 0; i < 8; i++) {
        w.field();
        w.decimal(detail::u16(f + 2 * i));
      }
      w.field();
      w.signedDecimal(static_cast<int8_t>(f[2 * StatsCounters]));
      for (size_t i = 8; i < StatsCounters; i++) {
        w.field();
        w.decimal(detail::u16(f + 2 * i));
      }
      break;
    case Boot:
      w.field();
      w.text(f[0] == RolePrimary ? "primary" : "secondary");
      w.field();
      w.hex(detail::u32(f + 1), 8);
      w.field();
      w.text(detail::sourceName(f[5]));
      break;
  }
  if (w.full) {
    out[0] = '\0';
    return 0;
  }
  const uint16_t crc = RemoteFrame::crc16Kermit(reinterpret_cast<const uint8_t *>(out), w.at);
  w.limit = MaxLine - 1;
  w.ch('*');
  w.hex(crc, 4);
  out[w.at] = '\0';
  return w.at;
}

// The LightState code for a lightStateName, or false for any other text.
inline bool lightStateCode(const char *name, uint8_t &code) {
  if (name == nullptr || !*name) return false;
  for (uint8_t s = 0; s < static_cast<uint8_t>(LightState::Count); s++) {
    if (strcmp(name, lightStateName(static_cast<LightState>(s))) == 0) {
      code = s;
      return true;
    }
  }
  return false;
}

// The cause code for a cause the ControlLoop log callback passes, or false for any other text.
inline bool causeCode(const char *cause, uint8_t &code) {
  if (cause == nullptr) return false;
  for (uint8_t c = 0; c < CauseCount; c++) {
    if (strcmp(cause, detail::causeName(c)) == 0) {
      code = c;
      return true;
    }
  }
  return false;
}

// Builds rows and owns the unit's 16-bit row counter, shared by every kind (it wraps).
class RowMaker {
 public:
  Row sec(uint32_t uptimeMs, bool present, uint8_t frames, const uint16_t peaks[RadarGateCount]) {
    Row r = start(Sec, uptimeMs, SecFields);
    r.fields[0] = present ? 1 : 0;
    r.fields[1] = frames;
    for (size_t g = 0; g < RadarGateCount; g++) detail::put16(r.fields + 2 + 2 * g, peaks[g]);
    return r;
  }
  Row on(uint32_t uptimeMs, uint8_t gate, uint16_t energy) {
    Row r = start(On, uptimeMs, 3);
    r.fields[0] = gate;
    detail::put16(r.fields + 1, energy);
    return r;
  }
  Row off(uint32_t uptimeMs) { return start(Off, uptimeMs, 0); }
  Row radar(uint32_t uptimeMs, bool live) { return flag(Radar, uptimeMs, live); }
  Row light(uint32_t uptimeMs, uint8_t from, uint8_t to, uint8_t cause) {
    Row r = start(Light, uptimeMs, 3);
    r.fields[0] = from;
    r.fields[1] = to;
    r.fields[2] = cause;
    return r;
  }
  Row link(uint32_t uptimeMs, bool up) { return flag(Link, uptimeMs, up); }
  // The text up to MaxFields characters; a character outside printable ASCII becomes a space.
  Row set(uint32_t uptimeMs, const char *text) {
    Row r = start(Set, uptimeMs, 0);
    while (text && text[r.fieldBytes] && r.fieldBytes < MaxFields) {
      const uint8_t c = static_cast<uint8_t>(text[r.fieldBytes]);
      r.fields[r.fieldBytes++] = (c < 0x20 || c > 0x7E) ? ' ' : c;
    }
    return r;
  }
  // The low 16 bits of each counter, then the last signal strength and a zero byte.
  Row stats(uint32_t uptimeMs, const LinkCounters &counters, uint16_t queueDropped, const RadioStats &radio) {
    Row r = start(Stats, uptimeMs, StatsFields);
    const uint32_t values[StatsCounters] = {counters.accepted,
                                counters.answers,
                                counters.rejected[static_cast<int>(LinkFrame::Reject::Length)],
                                counters.rejected[static_cast<int>(LinkFrame::Reject::Version)],
                                counters.rejected[static_cast<int>(LinkFrame::Reject::Kind)],
                                counters.rejected[static_cast<int>(LinkFrame::Reject::Check)],
                                counters.staleCounter,
                                queueDropped,
                                radio.polls,
                                radio.crcRejects,
                                radio.linkFaults,
                                counters.retiredSession};
    for (size_t i = 0; i < StatsCounters; i++)
      detail::put16(r.fields + 2 * i, static_cast<uint16_t>(values[i] & 0xFFFF));
    r.fields[2 * StatsCounters] = static_cast<uint8_t>(counters.lastRssi);
    r.fields[2 * StatsCounters + 1] = 0;
    return r;
  }
  // role: RolePrimary or RoleSecondary. settingsSource: 0 defaults, 1 overrides, 2 saved.
  Row boot(uint32_t uptimeMs, uint8_t role, uint32_t session, uint8_t settingsSource) {
    Row r = start(Boot, uptimeMs, 6);
    r.fields[0] = role;
    detail::put32(r.fields + 1, session);
    r.fields[5] = settingsSource;
    return r;
  }

 private:
  Row start(uint8_t kind, uint32_t uptimeMs, uint8_t fieldBytes) {
    Row r;
    memset(&r, 0, sizeof(r));
    r.kind = kind;
    r.counter = counter_++;
    r.uptimeMs = uptimeMs;
    r.fieldBytes = fieldBytes;
    return r;
  }
  Row flag(uint8_t kind, uint32_t uptimeMs, bool on) {
    Row r = start(kind, uptimeMs, 1);
    r.fields[0] = on ? 1 : 0;
    return r;
  }

  uint16_t counter_ = 0;
};

// Collects one second of radar energy: the per-gate peak and the frame count (saturating at 255).
class SecondAggregator {
 public:
  SecondAggregator() { reset(); }

  // Each radar report; one without energy is not counted.
  void frame(const RadarReport &report) {
    if (!report.hasEnergy) return;
    if (frames_ < 255) frames_++;
    for (size_t g = 0; g < RadarGateCount; g++)
      if (report.energy[g] > peaks_[g]) peaks_[g] = report.energy[g];
  }

  // True when at least 1000 ms have passed since it last returned true. The first call starts the
  // clock and returns false.
  bool due(uint32_t nowMs) {
    if (!started_) {
      started_ = true;
      lastMs_ = nowMs;
      return false;
    }
    if (nowMs - lastMs_ < IntervalMs) return false;
    lastMs_ = nowMs;
    return true;
  }

  // The second's values; starts the next second from zero.
  void take(uint8_t &frames, uint16_t peaks[RadarGateCount]) {
    frames = frames_;
    memcpy(peaks, peaks_, sizeof(peaks_));
    reset();
  }

  static constexpr uint32_t IntervalMs = 1000;

 private:
  void reset() {
    frames_ = 0;
    memset(peaks_, 0, sizeof(peaks_));
  }

  bool started_ = false;
  uint32_t lastMs_ = 0;
  uint8_t frames_;
  uint16_t peaks_[RadarGateCount];
};

// The rows a board makes on its own each pass: sec when a second has passed, on/off when presence
// changes, radar when the radar link changes, stats every StatsMs. Owns the second's aggregator.
// Start-up: the state before the first pass counts as absent with the radar stale, so the first pass
// emits `on` if presence is already true and `radar live` if the radar is already live, and nothing
// else; the first pass also starts the sec and stats clocks.
class RowSchedule {
 public:
  typedef void (*Emit)(const Row &row);
  static constexpr uint32_t StatsMs = 60000;

  // Each radar report.
  void frame(const RadarReport &report) { second_.frame(report); }

  // Once per pass. Emits at most one each of sec, on or off, radar and stats, in that order.
  void pass(uint32_t nowMs, bool present, bool radarLive, uint8_t triggerGate, uint16_t triggerEnergy,
            const LinkCounters &counters, uint16_t queueDropped, const RadioStats &radio, RowMaker &maker,
            Emit emit) {
    if (!started_) {
      started_ = true;
      statsMs_ = nowMs;
    }
    if (second_.due(nowMs)) {
      uint8_t frames;
      uint16_t peaks[RadarGateCount];
      second_.take(frames, peaks);
      emit(maker.sec(nowMs, present, frames, peaks));
    }
    if (present != present_) {
      present_ = present;
      emit(present ? maker.on(nowMs, triggerGate, triggerEnergy) : maker.off(nowMs));
    }
    if (radarLive != radarLive_) {
      radarLive_ = radarLive;
      emit(maker.radar(nowMs, radarLive));
    }
    if (nowMs - statsMs_ >= StatsMs) {
      statsMs_ = nowMs;
      emit(maker.stats(nowMs, counters, queueDropped, radio));
    }
  }

 private:
  SecondAggregator second_;
  bool started_ = false, present_ = false, radarLive_ = false;
  uint32_t statsMs_ = 0;
};

// The primary's rows waiting for an answer, oldest first. When full, a push drops the oldest.
class RowQueue {
 public:
  static constexpr uint8_t Capacity = 16;

  void push(const Row &row) {
    if (count_ == Capacity) {
      head_ = static_cast<uint8_t>((head_ + 1) % Capacity);
      count_--;
      dropped_++;
    }
    rows_[(head_ + count_) % Capacity] = row;
    count_++;
  }
  bool pop(Row &out) {
    if (!peekAt(0, out)) return false;
    head_ = static_cast<uint8_t>((head_ + 1) % Capacity);
    count_--;
    return true;
  }
  // The row `index` places behind the oldest, without removing anything.
  bool peekAt(uint8_t index, Row &out) const {
    if (index >= count_) return false;
    out = rows_[(head_ + index) % Capacity];
    return true;
  }
  uint8_t size() const { return count_; }
  uint32_t dropped() const { return dropped_; }

 private:
  Row rows_[Capacity];
  uint8_t head_ = 0, count_ = 0;
  uint32_t dropped_ = 0;
};

}  // namespace LogRows
