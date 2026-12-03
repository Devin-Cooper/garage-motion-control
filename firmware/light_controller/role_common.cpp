#include <Arduino.h>
#include <Adafruit_TinyUSB.h>
#include "role_common.h"
#include "board_profile.h"
#include "radio_nrf.h"

int pinIndex(int gpio) {
  if (gpio >= 0)
    for (int i = 0; i < PINS_COUNT; ++i)
      if (g_ADigitalPinMap[i] == static_cast<uint32_t>(gpio)) return i;
  return -1;
}

void drainUsb(UsbLines &usb) {
  const uint8_t *data;
  const size_t queued = usb.pending(data);
  if (!queued || !Serial) return;
  int capacity = Serial.availableForWrite();
  if (capacity <= 0) return;
  size_t count = min(queued, static_cast<size_t>(capacity));
  usb.consumed(Serial.write(data, count));
}

void radarLines(LineSink emit, const RadarScan &scan, bool configured) {
  const RadarInput &radar = scan.input;
  char line[160];
  if (configured) {
    snprintf(line, sizeof(line), "uart=OT%u baud=%lu lock=%d ot1_level=%d ot2_level=%d",
             scan.ot2 ? 2 : 1, scan.ot2 ? 256000ul : 115200ul, scan.locked && radar.live,
             digitalRead(pinIndex(Board::RadarOt1)), digitalRead(pinIndex(Board::RadarOt2)));
    emit(line);
  }
  if (radar.live && radar.latest.hasEnergy) {
    size_t used = snprintf(line, sizeof(line), "energy_g0_to_g15=");
    for (size_t i = 0; i < RadarGateCount; ++i)
      used += snprintf(line + used, sizeof(line) - used, "%s%u", i ? "," : "", radar.latest.energy[i]);
    emit(line);
  } else emit("energy_g0_to_g15=unavailable");
}

bool radarTune(LineSink emit, RadarService &service, const RadarScan &scan, bool configured, const char *command) {
  RadarAction action;
  if (!parseRadarAction(command, action) || action.operation == RadarOperation::ResetCount) {
    emit("error use radar read|mode energy|mode simple|window MIN MAX HOLD_S|gate N MOVE STILL");
  } else if (!configured || !scan.locked || !scan.input.live) {
    emit("error no locked radar stream");
  } else if (!service.request(action)) emit("error radar busy");
  else {
    emit("radar command accepted");
    return true;
  }
  return false;
}

static const char *sourceName(SettingsSource source) {
  switch (source) {
    case SettingsSource::Defaults: return "defaults";
    case SettingsSource::Overrides: return "overrides";
    case SettingsSource::Saved: return "saved";
  }
  return "";
}

void settingsBootLine(LineSink emit, SettingsSource source, const char *savedRecord) {
  char line[64];
  snprintf(line, sizeof(line), "settings source=%s saved_record=%s", sourceName(source), savedRecord);
  emit(line);
}

void detectCommand(LineSink emit, PresenceDetector &detector, SettingsSource &source, const char *savedRecord,
                   DetectSave save, SettingChanged changed, const char *command) {
  DetectAction action;
  if (!parseDetect(command, action)) {
    emit("error use detect show|gate N TRIGGER|range FIRST LAST|save|defaults");
  } else if (action.op == DetectOp::Show) {
    const DetectorSettings &s = detector.settings();
    char line[160];
    snprintf(line, sizeof(line), "source=%s", sourceName(source));
    emit(line);
    snprintf(line, sizeof(line), "range=%u-%u", s.firstGate, s.lastGate);
    emit(line);
    size_t used = snprintf(line, sizeof(line), "trigger_g0_to_g15=");
    for (size_t i = 0; i < RadarGateCount; ++i)
      used += snprintf(line + used, sizeof(line) - used, "%s%u", i ? "," : "", s.trigger[i]);
    emit(line);
    snprintf(line, sizeof(line), "saved_record=%s", savedRecord);
    emit(line);
  } else if (action.op == DetectOp::Save) {
    save(emit, source);
  } else {
    DetectorSettings next = detector.settings();
    if (!applyDetect(action, next) || !detector.setSettings(next)) {
      emit("error detect settings rejected");
      return;
    }
    source = action.op == DetectOp::Defaults ? SettingsSource::Defaults : SettingsSource::Overrides;
    emit("detect ok");
    char text[24];
    if (action.op == DetectOp::Gate) snprintf(text, sizeof(text), "gate %u %u", action.a, action.b);
    else if (action.op == DetectOp::Range) snprintf(text, sizeof(text), "range %u %u", action.a, action.b);
    else snprintf(text, sizeof(text), "defaults");
    changed(text);
  }
}

uint32_t drawLinkSession() {
  const uint32_t session = nrfRandom32();
  return session ? session : 1;  // 0 means "no primary heard" in a poll
}

void linkCountersLine(LineSink emit, const LinkCounters &c, const RadioOwner &owner, bool withAnswers) {
  char line[256];
  size_t used = snprintf(line, sizeof(line), "accepted=%lu", (unsigned long)c.accepted);
  if (withAnswers) used += snprintf(line + used, sizeof(line) - used, " answers=%lu", (unsigned long)c.answers);
  snprintf(line + used, sizeof(line) - used,
           " rej_length=%lu rej_version=%lu rej_kind=%lu rej_check=%lu stale=%lu retired=%lu rssi=%d "
           "crc_rejects=%lu link_faults=%lu rearms=%lu max_switch_us=%lu",
           (unsigned long)c.rejected[static_cast<int>(LinkFrame::Reject::Length)],
           (unsigned long)c.rejected[static_cast<int>(LinkFrame::Reject::Version)],
           (unsigned long)c.rejected[static_cast<int>(LinkFrame::Reject::Kind)],
           (unsigned long)c.rejected[static_cast<int>(LinkFrame::Reject::Check)], (unsigned long)c.staleCounter,
           (unsigned long)c.retiredSession, c.lastRssi, (unsigned long)owner.crcRejects(),
           (unsigned long)owner.linkFaults(), (unsigned long)owner.rearms(), (unsigned long)owner.maxSwitchUs());
  emit(line);
}

static uint32_t lastPassUs = 0, maxPassUs = 0;
static bool passSeen = false;

void passStarted(uint32_t fineUs) {
  if (passSeen && fineUs - lastPassUs > maxPassUs) maxPassUs = fineUs - lastPassUs;
  lastPassUs = fineUs;
  passSeen = true;
}

uint32_t takeMaxPassUs() {
  const uint32_t longest = maxPassUs;
  maxPassUs = 0;
  return longest;
}

uint32_t peekMaxPassUs() { return maxPassUs; }

bool takeRadarResult(RadarService &service, char (&copy)[RadarService::ResultBytes]) {
  const char *result = service.result();
  if (!result) return false;
  strncpy(copy, result, sizeof(copy) - 1);
  copy[sizeof(copy) - 1] = '\0';
  service.acknowledge();
  return true;
}

void PendingRadarResult::hold(const char *text) {
  if (waiting_) dropped_++;  // the newer result replaces the one still waiting
  strncpy(text_, text, sizeof(text_) - 1);
  text_[sizeof(text_) - 1] = '\0';
  waiting_ = true;
}

void PendingRadarResult::flush(UsbLines &usb) {
  if (waiting_ && usb.fits(text_, false)) {
    usb.line(text_, false);
    waiting_ = false;
  }
}

void readConsole(ConsoleHandler handle, void *context) {
  static char line[2 + LinkFrame::MaxCommand + 14];
  static size_t size = 0;
  static bool overflow = false;
  for (int i = 0; i < 32 && Serial.available(); ++i) {
    char ch = Serial.read();
    if (ch == '\r' || ch == '\n') {
      line[size] = 0;
      handle(context, line, size, overflow);
      size = 0;
      overflow = false;
    } else if (size < sizeof(line) - 1) line[size++] = ch;
    else overflow = true;
  }
}
