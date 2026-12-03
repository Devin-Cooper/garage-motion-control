// Secondary role: the radar service and presence detector, the link to the primary, and a
// status report over USB. All link decisions live in the natively tested headers.
#include "role.h"

#ifdef GARAGE_ROLE_SECONDARY
#include <Arduino.h>
#include <Adafruit_TinyUSB.h>
#include <new>
#include "radar_service.h"
#include "board_profile.h"
#include "console_text.h"
#include "detect_command.h"
#include "forward_command.h"
#include "light_machine.h"
#include "link_secondary.h"
#include "log_rows.h"
#include "presence_detector.h"
#include "radio_nrf.h"
#include "role_common.h"
#include "settings_store.h"
#include "usb_lines.h"

#ifndef GARAGE_PROMICRO_VARIANT
#error Use build.sh to select the ProMicro GPIO map.
#endif

RadarService radarService;
RadarScan scan;
PresenceDetector detector;
SettingsSource detectSource = SettingsSource::Defaults;
const char *savedRecord = "blank";  // what this boot's saved record was: a SettingsRecord::loadName
bool configured = false;  // radar pins valid and the radar service started
UsbLines usb;
// The link radio. Its constructor touches no hardware. Listening is switched per poll window.
RadioOwner owner(nrfRadioHw(), false);
alignas(SecondaryLink) uint8_t linkStorage[sizeof(SecondaryLink)];
SecondaryLink *radioLink = nullptr;
PendingRadarResult radarForUsb;  // a radar result waiting for room in the USB buffer
char radarCopy[RadarService::ResultBytes];
// A forwarded command's outcome waits this long for room in the USB buffer, then is dropped.
constexpr uint32_t OutcomeWaitMs = 2000;
bool outcomeWaiting = false;
uint32_t outcomeSinceMs = 0;

void usbLine(const char *line) { usb.line(line); }

// Log rows, printed as lines: this board's own (unit S) and the primary's from its answers (unit P).
LogRows::RowMaker rowMaker;
LogRows::RowSchedule schedule;

void printRow(char unit, const LogRows::Row &row) {
  char line[LogRows::MaxLine];
  if (LogRows::formatLine(unit, row, line)) usb.line(line);
}
void logRow(const LogRows::Row &row) { printRow('S', row); }
void logSetting(const char *text) { logRow(rowMaker.set(millis(), text)); }

// The link's record sink: SecondaryLink passes only records that decode, and stops at a bad one.
void primaryRecord(const uint8_t *record, uint8_t length) {
  LogRows::Row row;
  if (LogRows::decode(record, length, row)) printRow('P', row);
}

SettingsRecord::SaveGate saveGate;

// `detect save`: the secondary has no light work, so it may save at any time except within 2 s of
// the last attempt (one stall at a time).
void saveDetect(LineSink emit, SettingsSource &source) {
  const uint32_t now = millis();
  if (!saveGate.allowed(now)) {
    emit("error busy, retry");
    return;
  }
  SettingsRecord::Values values;
  values.detector = detector.settings();
  values.remoteEnabled = false;
  saveGate.attempted(now);
  if (settingsSave(SettingsRecord::RoleSecondary, values)) {
    source = SettingsSource::Saved;
    emit("saved");
    logSetting("saved");
  } else emit("error save failed");
}

void status() {
  char line[160];
  const DetectorStats &stats = detector.stats();
  usb.line("role=secondary");
  snprintf(line, sizeof(line), "radar=%s energy_mode=%d presence=%d trigger_gate=%u trigger_energy=%u",
           detector.linkLive() ? "live" : "stale", detector.energyMode(), detector.present(), stats.triggerGate,
           stats.triggerEnergy);
  usb.line(line);
  snprintf(line, sizeof(line), "frames=%lu dropped_reports=%lu disagreements=%lu dropped_usb_lines=%lu",
           (unsigned long)stats.frames, (unsigned long)scan.droppedReports, (unsigned long)stats.disagreements,
           (unsigned long)usb.dropped());
  usb.line(line);
  snprintf(line, sizeof(line), "link=%s polls=%lu answers=%lu", radioLink->linkUp() ? "up" : "lost",
           (unsigned long)radioLink->pollsSent(), (unsigned long)radioLink->counters().accepted);
  usb.line(line);
  linkCountersLine(usbLine, radioLink->counters(), owner, false);
  snprintf(line, sizeof(line), "p_inflight=%d dropped_replies=%lu max_pass_us=%lu dropped_radar_results=%lu",
           radioLink->commandInFlight(), (unsigned long)usb.droppedReplies(), (unsigned long)takeMaxPassUs(),
           (unsigned long)radarForUsb.dropped());
  usb.line(line);
  if (radioLink->primaryKnown()) {
    const LinkFrame::Answer &primary = radioLink->primary();
    const char *name = lightStateName(static_cast<LightState>(primary.lightState));
    char number[8];
    if (!*name) {
      snprintf(number, sizeof(number), "%u", (unsigned)primary.lightState);
      name = number;
    }
    snprintf(line, sizeof(line), "primary_state=%s primary_flags=0x%02x", name, (unsigned)primary.flags);
  } else snprintf(line, sizeof(line), "primary=unknown");
  usb.line(line);
  radarLines(usbLine, scan, configured);
}

const char *submitError(SecondaryLink::Submit result) {
  switch (result) {
    case SecondaryLink::Submit::Accepted: return nullptr;
    case SecondaryLink::Submit::Busy: return "error primary command in progress";
    case SecondaryLink::Submit::NoLink: return "error no link to primary";
    case SecondaryLink::Submit::TooLong: return ConsoleText::CommandTooLong;
    case SecondaryLink::Submit::BadText: return "error command text not allowed";
    case SecondaryLink::Submit::Exhausted: return "error restart the secondary";
  }
  return nullptr;
}

const char *outcomeError(SecondaryLink::Outcome outcome) {
  switch (outcome) {
    case SecondaryLink::Outcome::None:
    case SecondaryLink::Outcome::Done: return nullptr;
    case SecondaryLink::Outcome::NoReply: return "error no reply from primary";
    case SecondaryLink::Outcome::TimedOut: return "error primary command timed out";
    case SecondaryLink::Outcome::Restarted: return "error primary restarted, outcome unknown";
    case SecondaryLink::Outcome::Rejected: return "error primary rejected the command";
    case SecondaryLink::Outcome::Damaged: return "error reply damaged";
  }
  return nullptr;
}

// Prints a forwarded command's outcome once its framed output fits in the USB buffer. If it has not
// fitted for OutcomeWaitMs (the host is not reading), it is taken anyway; the framing call then
// refuses it and counts it in droppedReplies, and nothing is printed for it.
void deliverOutcome(uint32_t now) {
  uint16_t number, length;
  const char *reply;
  const SecondaryLink::Outcome outcome = radioLink->peekOutcome(number, reply, length);
  if (outcome == SecondaryLink::Outcome::None) {
    outcomeWaiting = false;
    return;
  }
  if (!outcomeWaiting) {
    outcomeWaiting = true;
    outcomeSinceMs = now;
  }
  const char *error = outcomeError(outcome);
  const bool fits = error ? usb.fitsFramedError(number, error) : usb.fitsFramedReply(number, reply, length);
  if (!fits && now - outcomeSinceMs < OutcomeWaitMs) return;
  radioLink->takeOutcome(number, reply, length);  // reply stays valid until the next submit
  outcomeWaiting = false;
  if (error) usb.framedError(number, error);
  else usb.framedReply(number, reply, length);
}

void handleLine(void *context, const char *line, size_t size, bool overflow) {
  const uint32_t now = *static_cast<const uint32_t *>(context);
  bool remoteOn = false;
  const ForwardCommand::Parsed forward = ForwardCommand::parse(overflow ? nullptr : line);
  if (overflow) usb.line(ConsoleText::CommandTooLong);
  else if (forward.kind == ForwardCommand::Kind::BadTag) usb.line("error use p <command> or p:<tag> <command>");
  else if (forward.kind != ForwardCommand::Kind::NotForward) {
    // Framed so the Mac tool can tie the reply to this line (0 is never a command number):
    //   untagged: R,<n>,sent when accepted, R,0,error,<message> when not;
    //   tagged:   R,<n>,sent,<tag> when accepted, R,0,refused,<tag>,<message> when not.
    // Only the command text is submitted; the tag never goes over the radio.
    const char *error = submitError(radioLink->submit(forward.command, now));
    const bool tagged = forward.kind == ForwardCommand::Kind::Tagged;
    const int tagLength = static_cast<int>(forward.tagLength);
    char framed[96];
    if (error && !tagged) usb.framedError(0, error);
    else {
      if (error) snprintf(framed, sizeof(framed), "R,0,refused,%.*s,%s", tagLength, forward.tag, error);
      else if (tagged)
        snprintf(framed, sizeof(framed), "R,%u,sent,%.*s", (unsigned)radioLink->commandNumber(), tagLength, forward.tag);
      else snprintf(framed, sizeof(framed), "R,%u,sent", (unsigned)radioLink->commandNumber());
      usb.line(framed, false);
    }
  } else if (!strcmp(line, "status")) status();
  else if (!strncmp(line, "radar ", 6)) radarTune(usbLine, radarService, scan, configured, line + 6);
  else if (!strncmp(line, "detect ", 7)) detectCommand(usbLine, detector, detectSource, savedRecord, saveDetect, logSetting, line + 7);
  else if (parseRemote(line, remoteOn)) usb.line("error remote is a primary command");
  else if (size) usb.line(ConsoleText::SecondaryUnknown);
}

bool validProfile() {
  const int pins[] = {Board::RadarOt1, Board::RadarOt2, Board::RadarTx};
  for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i) {
    if (pinIndex(pins[i]) < 0) return false;
    for (size_t j = 0; j < i; ++j)
      if (pins[i] == pins[j]) return false;
  }
  return true;
}

void roleSetup() {
  Serial.begin(115200);
  nrfFineClockBegin();
  // Starts on the defaults; a valid saved record replaces them. Reads flash only.
  SettingsRecord::Values saved;
  const SettingsRecord::Load load = settingsLoad(SettingsRecord::RoleSecondary, saved);
  savedRecord = SettingsRecord::loadName(load);
  if (load == SettingsRecord::Load::Ok && detector.setSettings(saved.detector)) detectSource = SettingsSource::Saved;
  settingsBootLine(usbLine, detectSource, savedRecord);
  nrfRadioBegin();
  const uint32_t session = drawLinkSession();
  radioLink = new (linkStorage) SecondaryLink(session);
  radioLink->setRecordSink(primaryRecord);
  configured = validProfile() &&
               radarService.begin(pinIndex(Board::RadarOt1), pinIndex(Board::RadarOt2), pinIndex(Board::RadarTx));
  // The saved record (if any) is already applied above, so the source is the one in use.
  logRow(rowMaker.boot(millis(), LogRows::RoleSecondary, session, static_cast<uint8_t>(detectSource)));
  usb.line("role=secondary");
}

// This pass's own log rows (at most one each of sec, on/off, radar and stats), printed with unit S.
void logRows(uint32_t now) {
  const LogRows::RadioStats radio = {radioLink->pollsSent(), owner.crcRejects(), owner.linkFaults()};
  schedule.pass(now, detector.present(), detector.linkLive(), detector.stats().triggerGate,
                detector.stats().triggerEnergy, radioLink->counters(), 0, radio, rowMaker, logRow);
}

// Link work for one pass. Nothing waits; each condition is re-evaluated on the next pass.
void serviceLink(uint32_t now) {
  // Build the poll's status from the detector.
  SecondaryStatus ours;
  ours.present = detector.present();
  ours.radarLive = detector.linkLive();
  ours.energyMode = detector.energyMode();
  ours.triggerGate = detector.stats().triggerGate;
  ours.triggerEnergy = detector.stats().triggerEnergy;

  // An answer taken here is checked and then always released.
  const uint8_t *payload;
  uint8_t length;
  int8_t rssi;
  if (owner.take(payload, length, rssi)) {
    radioLink->receive(payload, length, rssi, now);
    owner.release();
  }

  // A poll goes out only once the previous send has finished or been aborted.
  if (radioLink->pollDue(now)) {
    owner.listen(false);
    if (owner.state() == RadioOwner::State::LinkIdle) {
      uint8_t poll[LinkFrame::MaxPayload];
      const size_t size = radioLink->buildPoll(now, ours, poll);
      const bool pollSent = size && owner.send(poll, static_cast<uint8_t>(size));
      // Arm as soon as the poll is accepted: the owner starts reception in the same poll() that sees
      // the transmission end, so the receiver is ready when the primary's answer starts.
      if (pollSent) owner.listen(true);
    }
  }

  // Listening stays on only while the answer window is open.
  if (!radioLink->listening(now)) owner.listen(false);

  if (radioLink->tick(now)) {
    usb.line(radioLink->linkUp() ? "link up" : "link lost");
    logRow(rowMaker.link(now, radioLink->linkUp()));
  }
}

void roleLoop() {
  // The fine clock (30.5 us steps) times the pass and drives the radio owner; millis() everything else.
  const uint32_t fineUs = nrfFineMicros();
  passStarted(fineUs);
  drainUsb(usb);
  radarService.snapshot(scan);
  const uint32_t now = millis();
  owner.poll(fineUs, true);
  scan.input.expire(now);
  // Copied and acknowledged at once, so the radar service is never held busy while USB is not read.
  if (takeRadarResult(radarService, radarCopy)) radarForUsb.hold(radarCopy);
  radarForUsb.flush(usb);
  if (configured) {
    RadarReport report;
    while (radarService.nextReport(report)) {
      detector.report(report, now);
      schedule.frame(report);
    }
    detector.tick(now);
    // Take the request only when it can be sent, so the 5 s retry clock starts on a real send.
    if (scan.locked && !radarService.busy() && detector.takeEnergyRequest(now)) {
      RadarAction energy;
      energy.operation = RadarOperation::Energy;
      if (!radarService.request(energy)) usb.line("error energy mode request not sent");
    }
  }
  logRows(now);
  serviceLink(now);
  deliverOutcome(now);  // before the console: an outcome is printed ahead of anything a new line prints
  uint32_t clock = now;
  readConsole(handleLine, &clock);
}
#endif  // GARAGE_ROLE_SECONDARY
