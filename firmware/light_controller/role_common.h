#pragma once
// Arduino-facing code both roles share, compiled into both: pin lookup, the USB drain, the radar
// status lines and the `radar` and `detect` commands, the settings boot line, the console line
// reader, the link session draw, the link counters status line, the radar result hand-off to USB,
// and the loop pass timing (max_pass_us).

#include <stddef.h>
#include <stdint.h>

#include "detect_command.h"
#include "link_primary.h"
#include "presence_detector.h"
#include "radar_scan.h"
#include "radio_owner.h"
#include "radar_service.h"
#include "usb_lines.h"

// Profile values are native Nordic GPIO numbers, never Arduino pin indices.
int pinIndex(int gpio);

// Where a command's output lines go: the role's USB, or on the primary a link command's reply.
typedef void (*LineSink)(const char *line);

// Writes as much of the queued USB text as the host will take, without waiting.
void drainUsb(UsbLines &usb);

// The `uart=` and `energy_g0_to_g15=` status lines.
void radarLines(LineSink emit, const RadarScan &scan, bool configured);

// `radar ...` commands; `command` is the text after `radar `. Replies through emit. Returns true when
// the radar service accepted the request (its result arrives later through RadarService::result).
bool radarTune(LineSink emit, RadarService &service, const RadarScan &scan, bool configured, const char *command);

// Runs `detect save` for the role: replies through emit, and moves `source` to Saved only when the
// save succeeded. The only path to settingsSave.
typedef void (*DetectSave)(LineSink emit, SettingsSource &source);

// Told what changed when a setting is applied (`gate N T`, `range F L`, `defaults`), for the log.
typedef void (*SettingChanged)(const char *text);

// `detect ...` commands; `command` is the text after `detect `. Replies through emit. A change goes
// to the detector at once, moves `source` to Overrides (Defaults for `detect defaults`) and is
// reported to `changed`. `detect save` is handed to `save`. `savedRecord` is what happened to the
// saved record at this boot (a SettingsRecord::loadName, `ignored` or `pending`), shown by `detect show`.
void detectCommand(LineSink emit, PresenceDetector &detector, SettingsSource &source, const char *savedRecord,
                   DetectSave save, SettingChanged changed, const char *command);

// The line reporting where this boot's detector settings came from, once that is decided.
void settingsBootLine(LineSink emit, SettingsSource source, const char *savedRecord);

// Reads up to 32 characters from the USB console per call and hands each finished line to
// handle. overflow is true when the line was longer than the buffer (the text is then unusable).
// The buffer holds `p:<8-character tag> ` and an 80-byte forwarded command.
typedef void (*ConsoleHandler)(void *context, const char *line, size_t size, bool overflow);
void readConsole(ConsoleHandler handle, void *context);

// A random non-zero session for this boot's link (0 means "no primary heard" in a poll). Waits
// for the random number generator: power-up only.
uint32_t drawLinkSession();

// One status line of link counters. The secondary has no answers counter of its own.
void linkCountersLine(LineSink emit, const LinkCounters &counters, const RadioOwner &owner, bool withAnswers);

// Call at the start of every roleLoop pass with the fine clock (nrfFineMicros()). takeMaxPassUs
// returns the longest interval between the starts of two consecutive passes since it was last
// called, and starts a new measurement; peekMaxPassUs returns it without starting a new one.
void passStarted(uint32_t fineUs);
uint32_t takeMaxPassUs();
uint32_t peekMaxPassUs();

// Copies a radar result, if there is one, and acknowledges it at once, so the radar service is never
// held busy waiting on USB or the radio. Returns false when there is none.
bool takeRadarResult(RadarService &service, char (&copy)[RadarService::ResultBytes]);

// One radar result waiting for room in the USB buffer. A newer one replaces it and counts a drop.
class PendingRadarResult {
 public:
  void hold(const char *text);
  // Prints the waiting result once it fits (it may use the reply reserve).
  void flush(UsbLines &usb);
  uint32_t dropped() const { return dropped_; }

 private:
  char text_[RadarService::ResultBytes];
  bool waiting_ = false;
  uint32_t dropped_ = 0;
};
