// Primary role: hardware I/O around ControlLoop (pins, USB commands, the radar service, the
// radio and the status pixel). All decisions live in the natively tested headers.
#include "role.h"

#ifdef GARAGE_ROLE_PRIMARY
#include <Arduino.h>
#include <Adafruit_TinyUSB.h>
#include <Adafruit_NeoPixel.h>
#include <new>
#include "radar_service.h"
#include "board_profile.h"
#include "answer_hold.h"
#include "console_text.h"
#include "control_loop.h"
#include "detect_command.h"
#include "link_primary.h"
#include "log_rows.h"
#include "radar_origin.h"
#include "radio_nrf.h"
#include "role_common.h"
#include "settings_store.h"
#include "usb_lines.h"

#ifndef GARAGE_PROMICRO_VARIANT
#error Use build.sh to select the ProMicro GPIO map.
#endif

constexpr uint16_t TapRepeats = 60, HoldRepeats = 1280;

RadarService radarService;
RadarScan scan;
SettingsSource detectSource = SettingsSource::Defaults;
// What this boot's saved record was: `pending` until the JP power-up hold is decided, then
// `ignored` or a SettingsRecord::loadName.
const char *savedRecord = "pending";
BootHold bootHold(false, 0);  // replaced in roleSetup from the first JP read
bool bootDecided = false;     // the hold's decision has been acted on
bool configured = false;    // board profile valid
int jpPin = -1, bypassPin = -1;
alignas(ControlLoop) uint8_t controlStorage[sizeof(ControlLoop)];
ControlLoop *control = nullptr;  // constructed in setup once the inputs can be read
alignas(PrimaryLink) uint8_t linkStorage[sizeof(PrimaryLink)];
PrimaryLink *radioLink = nullptr;  // exists exactly when the control loop does
Adafruit_NeoPixel pixel(1, pinIndex(Board::StatusPixel), NEO_GRB + NEO_KHZ800);
Rgb shown = {0, 0, 0};
bool pixelWritten = false;

// Shares the radio between light frames and the link. Its constructor touches no hardware.
RadioOwner owner(nrfRadioHw(), true);
void radioBeginFrame(const uint8_t *body) { owner.beginFrame(body); }
bool radioFrameDone() { return owner.frameDone(); }
void radioReset() { owner.resetLight(); }

RadioPort radioPort() {
  RadioPort port;
  port.beginFrame = radioBeginFrame;
  port.frameDone = radioFrameDone;
  port.reset = radioReset;
  return port;
}

UsbLines usb;

// Log rows. They go to the link's queue and ride in answers; none is printed here.
LogRows::RowMaker rowMaker;
LogRows::RowSchedule schedule;
uint32_t linkSession = 0;

void logRow(const LogRows::Row &row) {
  if (radioLink) radioLink->rows().push(row);
}
void logSetting(const char *text) { logRow(rowMaker.set(millis(), text)); }

// Asynchronous lines (state changes, radar results, faults) always go to USB, never into a reply.
void diagnostic(const char *line) { usb.line(line); }

// Where command output goes. execute() sets it for the command it runs and restores it on exit,
// so nothing written outside a link command's execution can land in a reply.
struct OutputTarget {
  bool link;
  uint32_t ticket;  // the link command's ReplyStore ticket; a stale ticket changes nothing
};
OutputTarget target = {false, 0};

// The only way command output is written.
void emit(const char *line) {
  if (target.link) radioLink->reply().append(target.ticket, line);
  else usb.line(line);
}

// No sequence running and no light frame on the air.
bool sequencerIdleNow() {
  return !control ||
         (control->sequencer().state() == Sequencer::State::Idle && !control->sequencer().frameInFlight());
}

SettingsRecord::SaveGate saveGate;

// `detect save`: refused within 2 s of the last attempt and unless the lights are settled, because
// each save stalls the whole chip. Saves the detector settings and the remote-enabled flag.
void saveDetect(LineSink out, SettingsSource &source) {
  if (!control) {
    out("error control loop not running");
    return;
  }
  const uint32_t now = millis();
  if (!saveGate.allowed(now) || !SettingsRecord::saveAllowed(control->machine().state(), sequencerIdleNow())) {
    out("error busy, retry");
    return;
  }
  SettingsRecord::Values values;
  values.detector = control->detector().settings();
  values.remoteEnabled = radioLink->remoteEnabled();
  saveGate.attempted(now);
  if (settingsSave(SettingsRecord::RolePrimary, values)) {
    source = SettingsSource::Saved;
    out("saved");
    logSetting("saved");
  } else out("error save failed");
}

RadarRouter router;
PendingRadarResult radarForUsb;  // a USB-bound radar result waiting for room

// Answers encoded but never handed to the radio (PrimaryLink counts the ones that were, in `answers`).
uint32_t answersLate = 0;       // held until the 10 ms deadline passed
uint32_t answersAbandoned = 0;  // given up because light work started
uint32_t answersRefused = 0;    // due, but the radio owner was not free or refused the send

void logChange(uint32_t nowMs, const char *from, const char *to, const char *cause) {
  char line[96];
  snprintf(line, sizeof(line), "%lu state %s -> %s (%s)", (unsigned long)nowMs, from, to, cause);
  diagnostic(line);
  uint8_t fromCode, toCode, causeCode;
  if (LogRows::lightStateCode(from, fromCode) && LogRows::lightStateCode(to, toCode) &&
      LogRows::causeCode(cause, causeCode))
    logRow(rowMaker.light(nowMs, fromCode, toCode, causeCode));
}

RawInputs readInputs() {
  RawInputs raw;
  raw.jpPressed = digitalRead(jpPin) == LOW;
  raw.bypassExtended = digitalRead(bypassPin) == HIGH;
  return raw;
}

const char *sequencerName(Sequencer::State state) {
  switch (state) {
    case Sequencer::State::Idle: return "idle";
    case Sequencer::State::Sending: return "sending";
    case Sequencer::State::Gap: return "gap";
  }
  return "";
}

// resetPass: a `status` typed on this board's USB starts a new max_pass_us measurement; a forwarded
// one only reads it, so a remote `p status` does not disturb a measurement taken at the board.
void status(uint32_t now, bool resetPass) {
  char line[160];
  const uint32_t maxPass = resetPass ? takeMaxPassUs() : peekMaxPassUs();
  emit("role=primary");
  if (!control) {
    snprintf(line, sizeof(line), "control=stopped reason=%s dropped_usb_lines=%lu max_pass_us=%lu",
             configured ? "radar_service_failed" : "invalid_profile", (unsigned long)usb.dropped(),
             (unsigned long)maxPass);
    emit(line);
    radarLines(emit, scan, configured);
    return;
  }
  const Sequencer &sequencer = control->sequencer();
  PresenceDetector &detector = control->detector();
  const DetectorStats &stats = detector.stats();
  snprintf(line, sizeof(line), "state=%s deadline_ms=%lu override=%d jp=%d",
           lightStateName(control->machine().state()), (unsigned long)control->msToDeadline(now),
           control->bypassExtended(), control->jpLevel());
  emit(line);
  snprintf(line, sizeof(line),
           "sequencer=%s step=%u counter=%u radio_faults=%lu dropped_events=%lu rejected_starts=%lu "
           "hfclk_restarts=%lu",
           sequencerName(sequencer.state()), sequencer.step(), sequencer.counter(),
           (unsigned long)sequencer.faults(), (unsigned long)control->events().dropped(),
           (unsigned long)control->rejectedStarts(), (unsigned long)owner.hfclkRestarts());
  emit(line);
  snprintf(line, sizeof(line), "radar=%s energy_mode=%d presence=%d trigger_gate=%u trigger_energy=%u",
           detector.linkLive() ? "live" : "stale", detector.energyMode(), detector.present(), stats.triggerGate,
           stats.triggerEnergy);
  emit(line);
  snprintf(line, sizeof(line), "frames=%lu dropped_reports=%lu disagreements=%lu dropped_usb_lines=%lu",
           (unsigned long)stats.frames, (unsigned long)scan.droppedReports, (unsigned long)stats.disagreements,
           (unsigned long)usb.dropped());
  emit(line);
  const LinkCounters &counters = radioLink->counters();
  if (radioLink->heard())
    snprintf(line, sizeof(line), "remote=%s heard_ms=%lu remote_presence=%d remote_gate=%u remote_energy=%u",
             radioLink->remoteEnabled() ? "on" : "off", (unsigned long)radioLink->heardAgoMs(now), radioLink->remotePresent(now),
             radioLink->remoteTriggerGate(), radioLink->remoteTriggerEnergy());
  else
    snprintf(line, sizeof(line), "remote=%s heard_ms=never remote_presence=0 remote_gate=%u remote_energy=%u",
             radioLink->remoteEnabled() ? "on" : "off", radioLink->remoteTriggerGate(), radioLink->remoteTriggerEnergy());
  emit(line);
  linkCountersLine(emit, counters, owner, true);
  snprintf(line, sizeof(line),
           "max_pass_us=%lu dropped_radar_results=%lu answers_late=%lu answers_abandoned=%lu answers_refused=%lu",
           (unsigned long)maxPass, (unsigned long)radarForUsb.dropped(), (unsigned long)answersLate,
           (unsigned long)answersAbandoned, (unsigned long)answersRefused);
  emit(line);
  size_t used = snprintf(line, sizeof(line), "clear_peak_g0_to_g15=");
  for (size_t i = 0; i < RadarGateCount; ++i)
    used += snprintf(line + used, sizeof(line) - used, "%s%u", i ? "," : "", stats.clearPeak[i]);
  emit(line);
  radarLines(emit, scan, configured);
}

// Numbered USB buttons, using the Uno numbering. 0 and 2 are handled as cancel and off.
void button(int number, uint32_t now, uint32_t nowUs, bool fromLink) {
  uint8_t command = 0;
  uint16_t repeats = TapRepeats;
  switch (number) {
    case 1: command = RemoteFrame::On; break;
    case 3: command = RemoteFrame::Confirm; break;
    case 4: command = RemoteFrame::BrightnessUp; break;
    case 5: command = RemoteFrame::BrightnessDown; break;
    case 6: command = RemoteFrame::TemperatureUp; break;
    case 7:
      command = RemoteFrame::TemperatureDown;
      repeats = HoldRepeats;
      break;
    case 8: command = RemoteFrame::Cycle; break;
    case 9: command = RemoteFrame::Nightlight; break;
    case 10:
    case 11:
    case 12:
    case 13:
    case 14: emit("error group buttons were removed"); return;
    default: emit(ConsoleText::PrimaryUnknown); return;
  }
  control->manual(command, repeats, now, nowUs, fromLink);
}

// Runs one command line from USB (origin Usb) or from the link (origin Link, with its reply ticket).
void execute(const char *line, uint32_t now, uint32_t nowUs, RadarOrigin origin, uint32_t ticket) {
  const OutputTarget saved = target;
  const bool fromLink = origin == RadarOrigin::Link;
  target.link = fromLink;
  target.ticket = fromLink ? ticket : 0;
  const size_t size = strlen(line);
  bool remoteOn = false;
  const bool manual = !strcmp(line, "cancel") || !strcmp(line, "0") || !strcmp(line, "off") ||
                      !strcmp(line, "2") || !strcmp(line, "resume") || !strcmp(line, "a") ||
                      (size && strspn(line, "0123456789") == size && size <= 2);
  if (!strcmp(line, "status")) status(now, !fromLink);
  else if (!strncmp(line, "radar ", 6)) {
    if (radarTune(emit, radarService, scan, configured, line + 6)) router.sent(origin, target.ticket);
  } else if (!strncmp(line, "detect ", 7)) {
    if (!control) emit("error control loop not running");
    else detectCommand(emit, control->detector(), detectSource, savedRecord, saveDetect, logSetting, line + 7);
  } else if (parseRemote(line, remoteOn)) {
    if (!control) emit("error control loop not running");
    else {
      radioLink->setRemoteEnabled(remoteOn);
      detectSource = SettingsSource::Overrides;
      emit(remoteOn ? "remote on" : "remote off");
      logSetting(remoteOn ? "remote on" : "remote off");
    }
  } else if (manual && !control) emit("error control loop not running");
  else if (!strcmp(line, "cancel") || !strcmp(line, "0")) control->manualCancel(now, nowUs, fromLink);
  else if (!strcmp(line, "off") || !strcmp(line, "2"))
    control->manual(RemoteFrame::Off, TapRepeats, now, nowUs, fromLink);
  else if (!strcmp(line, "resume") || !strcmp(line, "a")) control->resume();
  else if (manual) button(atoi(line), now, nowUs, fromLink);
  else if (size) emit(ConsoleText::PrimaryUnknown);
  target = saved;
}

struct Clock {
  uint32_t now, nowUs;
};

void handleLine(void *context, const char *line, size_t, bool overflow) {
  const Clock &clock = *static_cast<const Clock *>(context);
  if (overflow) usb.line(ConsoleText::CommandTooLong);
  else execute(line, clock.now, clock.nowUs, RadarOrigin::Usb, 0);
}

// At most one command from the link per pass. Its output becomes the stored reply, frozen here
// unless a radar request it made is still waiting (the result then finishes it).
void linkCommand(uint32_t now, uint32_t nowUs) {
  char text[LinkFrame::MaxCommand + 1];
  uint16_t number;
  uint32_t ticket;
  if (!radioLink->takeCommand(text, number, ticket)) return;
  control->linkCommandSeen(now);
  execute(text, now, nowUs, RadarOrigin::Link, ticket);
  if (!router.pendingForLink(ticket)) radioLink->reply().finish(ticket);
}

// A radar result is copied and acknowledged in the pass it appears, so the radar service is never
// held busy waiting on USB or the radio, then routed by who asked for it.
char radarCopy[RadarService::ResultBytes];
void radarResult() {
  if (takeRadarResult(radarService, radarCopy)) {
    const ReplyStore *reply = radioLink ? &radioLink->reply() : nullptr;
    const uint32_t current = reply ? reply->ticket() : 0;
    const bool running = reply && reply->state() == LinkFrame::ReplyRunning;
    switch (router.result(current, running, ConsoleText::isError(radarCopy))) {
      case RadarRouter::Route::Usb:
        radarForUsb.hold(radarCopy);
        break;
      case RadarRouter::Route::LinkReply: {
        char *line = radarCopy;
        for (char *nl = strchr(line, '\n'); nl; line = nl + 1, nl = strchr(line, '\n')) {
          *nl = '\0';
          radioLink->reply().append(current, line);
        }
        if (*line) radioLink->reply().append(current, line);
        radioLink->reply().finish(current);
        break;
      }
      case RadarRouter::Route::Discard: break;
    }
  }
  radarForUsb.flush(usb);
}

void command(uint32_t now, uint32_t nowUs) {
  Clock clock = {now, nowUs};
  readConsole(handleLine, &clock);
}

bool validProfile() {
  const int pins[] = {Board::RadarOt1, Board::RadarOt2, Board::RadarTx, Board::Jp, Board::Bypass, Board::StatusPixel};
  for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i) {
    if (pinIndex(pins[i]) < 0) return false;
    for (size_t j = 0; j < i; ++j)
      if (pins[i] == pins[j]) return false;
  }
  return true;
}

// Everything roleSetup starts; returns early, leaving control null, when the board cannot run.
void startControl() {
  configured = validProfile();
  if (!configured) return;
  jpPin = pinIndex(Board::Jp);
  bypassPin = pinIndex(Board::Bypass);
  pinMode(jpPin, INPUT_PULLUP);
  pinMode(bypassPin, INPUT_PULLUP);
  if (!radarService.begin(pinIndex(Board::RadarOt1), pinIndex(Board::RadarOt2), pinIndex(Board::RadarTx))) return;
  nrfRadioBegin();
  // One read of JP serves both the debouncer and the power-up hold. Start-up never waits on the
  // hold: the control loop starts on the defaults and sends the boot Off now, before the random
  // number generator is asked for the link session, so the boot Off never depends on it.
  const RawInputs initial = readInputs();
  bootHold = BootHold(initial.jpPressed, millis());
  control = new (controlStorage) ControlLoop(radioPort(), initial, millis(), micros());
  linkSession = drawLinkSession();
  radioLink = new (linkStorage) PrimaryLink(linkSession);  // exists exactly when the control loop does
  owner.listen(true);  // stays on; the owner listens whenever the sequencer is idle
  control->setLog(logChange);
  pixel.begin();
}

void roleSetup() {
  Serial.begin(115200);
  nrfFineClockBegin();
  startControl();
  usb.line("role=primary");  // also when the control loop could not be created
}

// This pass's own log rows (at most one each of sec, on/off, radar and stats), into the link's queue.
void logRows(uint32_t now) {
  PresenceDetector &detector = control->detector();
  const LogRows::RadioStats radio = {0, owner.crcRejects(), owner.linkFaults()};  // the primary builds no polls
  schedule.pass(now, detector.present(), detector.linkLive(), detector.stats().triggerGate,
                detector.stats().triggerEnergy, radioLink->counters(),
                static_cast<uint16_t>(radioLink->rows().dropped() & 0xFFFF), radio, rowMaker, logRow);
}

// Acts once on the JP power-up hold: applies a valid saved record when it says UseSaved, unless a
// command has already changed the settings (the record is then reported `skipped`). Reads flash only.
void bootSettings(uint32_t now, bool jpPressed) {
  if (bootDecided) return;
  const BootHold::Decision decision = bootHold.update(jpPressed, now);
  if (decision == BootHold::Decision::Pending) return;
  bootDecided = true;
  if (decision == BootHold::Decision::IgnoreSaved) savedRecord = "ignored";
  else {
    SettingsRecord::Values saved;
    const SettingsRecord::Load load = settingsLoad(SettingsRecord::RolePrimary, saved);
    savedRecord = SettingsRecord::loadName(load);
    if (load == SettingsRecord::Load::Ok && detectSource != SettingsSource::Defaults) {
      savedRecord = "skipped";  // valid, but the console changed the settings first
    } else if (load == SettingsRecord::Load::Ok && control->detector().setSettings(saved.detector)) {
      radioLink->setRemoteEnabled(saved.remoteEnabled);
      detectSource = SettingsSource::Saved;
    }
  }
  settingsBootLine(diagnostic, detectSource, savedRecord);
  // The boot row waits for this decision so it carries the settings actually in use.
  logRow(rowMaker.boot(now, LogRows::RolePrimary, linkSession, static_cast<uint8_t>(detectSource)));
}

AnswerHold held;

// Link work for one pass, between owner.poll and the control loop's pass. fineUs is the fine clock
// read at the start of the pass (the time owner.poll was given); now is millis().
// Invariant: every taken packet is released either in the pass it was taken (no answer to send) or
// in the pass its held answer is sent, dropped or abandoned. AnswerHold enforces the 10 ms answer
// deadline, so an answer can never stay held past AnswerHold::DeadlineUs. While a packet is held the
// owner does not re-arm reception, which keeps the radio idle and ready for the delayed answer.
void serviceLink(uint32_t now, uint32_t fineUs, bool sequencerIdle) {
  radioLink->tick(now);
  if (held.holding()) {
    if (!sequencerIdle) {  // light work has started or is about to: it wins, the answer is abandoned
      held.clear();
      owner.release();
      answersAbandoned++;
    } else {
      switch (held.due(fineUs)) {
        case AnswerHold::Action::Wait: break;
        case AnswerHold::Action::Send:
          // The answer goes out only from LinkIdle; any other state means it cannot be sent now.
          if (owner.state() == RadioOwner::State::LinkIdle && owner.send(held.data(), held.length()))
            radioLink->noteAnswerSent();
          else answersRefused++;
          held.clear();
          owner.release();  // sent or not
          break;
        case AnswerHold::Action::Drop:
          held.clear();
          owner.release();
          answersLate++;
          break;
      }
    }
  } else {
    const uint8_t *payload;
    uint8_t length;
    int8_t rssi;
    if (owner.take(payload, length, rssi)) {
      PrimaryStatus status;
      status.lightState = static_cast<uint8_t>(control->machine().state());
      status.localPresent = control->detector().present();
      status.radarLive = control->detector().linkLive();
      status.energyMode = control->detector().energyMode();
      status.overrideOn = control->bypassExtended();
      status.jp = control->jpLevel();
      status.paused = control->machine().state() == LightState::Paused;
      uint8_t answer[LinkFrame::MaxPayload];
      const size_t answerLength = radioLink->receive(payload, length, rssi, now, status, answer);
      if (answerLength) held.hold(answer, static_cast<uint8_t>(answerLength), fineUs);  // packet stays held
      else owner.release();
    }
  }
  control->setRemotePresence(radioLink->remotePresent(now));
}

void roleLoop() {
  // Two time bases, never mixed: the fine clock (30.5 us steps) for pass timing, the radio owner and
  // the answer hold; millis() and micros() (976.6 us steps) for the control loop and the sequencer,
  // exactly as before the link existed.
  const uint32_t fineUs = nrfFineMicros();
  passStarted(fineUs);
  drainUsb(usb);
  radarService.snapshot(scan);
  const uint32_t now = millis(), nowUs = micros();
  // This reflects the previous pass. A sequence started later in this pass reaches the radio through
  // beginFrame, which pre-empts the link inside RadioOwner; the 2 ms bound on the first frame depends
  // on that path, not on this flag.
  const bool sequencerIdle = sequencerIdleNow();
  owner.poll(fineUs, sequencerIdle);
  if (control) serviceLink(now, fineUs, sequencerIdle);
  scan.input.expire(now);
  radarResult();
  if (control) {
    RadarReport report;
    while (radarService.nextReport(report)) {
      control->radarReport(report, now);
      schedule.frame(report);
    }
    // Take the request only when it can be sent, so the 5 s retry clock starts on a real send.
    if (scan.locked && !radarService.busy() && control->detector().takeEnergyRequest(now)) {
      RadarAction energy;
      energy.operation = RadarOperation::Energy;
      if (radarService.request(energy)) router.sent(RadarOrigin::Auto, 0);
      else diagnostic("error energy mode request not sent");
    }
  }
  if (control) linkCommand(now, nowUs);
  command(now, nowUs);
  if (!control) return;
  const RawInputs raw = readInputs();
  bootSettings(now, raw.jpPressed);
  control->pass(now, nowUs, raw);
  const Rgb colour = control->colour(now);
  if ((!pixelWritten || !(colour == shown)) && !control->sequencer().frameInFlight()) {
    pixel.setPixelColor(0, colour.r, colour.g, colour.b);
    pixel.show();
    shown = colour;
    pixelWritten = true;
  }
  logRows(now);
}
#endif  // GARAGE_ROLE_PRIMARY
