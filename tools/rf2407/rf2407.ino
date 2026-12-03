// USB receive diagnostics for the Inspire Gateway long-frame channel.
// Build with the Inspire_Gateway/nRF52840/src directory on the include path.
#include <Arduino.h>
#include <Adafruit_TinyUSB.h>
#include <nrf.h>

#include "protocols/2ano4_25w2r4g.h"

using Reference = Fcc2ano425w2r4gProtocol;

constexpr uint32_t reportIntervalMs = 100;
constexpr uint32_t sampleIntervalUs = 50;
constexpr uint32_t sampleTimeoutUs = 100;
constexpr uint32_t usbBaud = 921600;
static_assert(Reference::RF_CHANNEL == 7, "Expected Nordic channel 7");

// The remote's packet runs past the reference's 188-byte body, so capture the
// longest static body the radio supports. The reference decoder reads the start.
constexpr size_t captureBytes = 255;
union CaptureBuffer {
  RadioPacketBuffer reference;
  uint8_t bytes[captureBytes];
};

CaptureBuffer packet;
CaptureBuffer example;
uint32_t reportStartedMs;
uint32_t sampleStartedUs;
uint32_t sampleCount;
uint32_t addressHits;
uint32_t referenceHits;
bool samplePending;
bool exampleMatches;
int peakDbm;

struct CapturedFrame {
  CaptureBuffer packet;
  uint32_t sequence;
  uint32_t timestampUs;
  uint32_t dropped;
};

constexpr size_t frameCapacity = 32;
CapturedFrame frames[frameCapacity];
size_t frameHead;
size_t frameCount;
uint32_t sequence;
uint32_t dropped;
bool capturing;
bool draining;
char command[24];
size_t commandLength;
bool commandOverflow;

char output[768];
size_t outputLength;
size_t outputSent;

void armReceiver() {
  NRF_RADIO->PACKETPTR = reinterpret_cast<uintptr_t>(&packet);
  NRF_RADIO->EVENTS_END = 0;
  NRF_RADIO->EVENTS_DISABLED = 0;
  NRF_RADIO->EVENTS_RSSIEND = 0;
  samplePending = false;
  NRF_RADIO->TASKS_RXEN = 1;
}

void sampleSignal() {
  const uint32_t nowUs = micros();
  if (samplePending) {
    if (NRF_RADIO->EVENTS_RSSIEND) {
      const int dbm = -int(NRF_RADIO->RSSISAMPLE);
      if (!sampleCount || dbm > peakDbm) peakDbm = dbm;
      ++sampleCount;
      samplePending = false;
    } else if (nowUs - sampleStartedUs >= sampleTimeoutUs) {
      NRF_RADIO->TASKS_RSSISTOP = 1;
      samplePending = false;
    }
  }
  // RSSI can be sampled as soon as the receiver is active, before address lock.
  if (!samplePending && nowUs - sampleStartedUs >= sampleIntervalUs &&
      NRF_RADIO->STATE == RADIO_STATE_STATE_Rx) {
    NRF_RADIO->EVENTS_RSSIEND = 0;
    NRF_RADIO->TASKS_RSSISTART = 1;
    sampleStartedUs = nowUs;
    samplePending = true;
  }
}

void receivePacket() {
  if (!NRF_RADIO->EVENTS_END || !NRF_RADIO->EVENTS_DISABLED) return;
  const uint32_t timestampUs = micros();
  const bool matches = Reference::receivedPacket(packet.reference).length != 0;
  if (capturing) {
    ++sequence;
    if (frameCount < frameCapacity) {
      frames[(frameHead + frameCount) % frameCapacity] = {packet, sequence, timestampUs, dropped};
      ++frameCount;
    } else {
      ++dropped;
    }
  }
  if (!capturing && (addressHits == 0 || (matches && !exampleMatches))) {
    example = packet;
    exampleMatches = matches;
  }
  ++addressHits;
  if (matches) ++referenceHits;
  armReceiver();
}

void appendHex(const uint8_t *bytes, size_t size) {
  constexpr char digits[] = "0123456789ABCDEF";
  for (size_t i = 0; i < size; ++i) {
    output[outputLength++] = digits[bytes[i] >> 4];
    output[outputLength++] = digits[bytes[i] & 0x0F];
  }
}

void appendPacket(const ReceivedPacketView &view, const CaptureBuffer &buffer) {
  appendHex(view.payload, view.length);
  constexpr char bodyLabel[] = " payload=";
  memcpy(output + outputLength, bodyLabel, sizeof(bodyLabel) - 1);
  outputLength += sizeof(bodyLabel) - 1;
  appendHex(buffer.bytes, captureBytes);
  output[outputLength++] = '\n';
}

void reportWindow(uint32_t nowMs, bool captureWindow) {
  outputSent = 0;
  char peak[12] = "NA";
  if (sampleCount) snprintf(peak, sizeof(peak), "%d", peakDbm);
  outputLength = snprintf(output, sizeof(output),
      "RF2407 freq_mhz=2407 t_ms=%lu samples=%lu peak_dbm=%s address_hits=%lu reference_hits=%lu\n",
      (unsigned long)nowMs, (unsigned long)sampleCount, peak,
      (unsigned long)addressHits, (unsigned long)referenceHits);
  if (captureWindow) {
    --outputLength;  // Extend the summary before its newline.
    outputLength += snprintf(output + outputLength, sizeof(output) - outputLength,
        " seq=%lu dropped=%lu\n", (unsigned long)sequence, (unsigned long)dropped);
    return;
  }
  if (!addressHits) return;

  outputLength += snprintf(output + outputLength, sizeof(output) - outputLength,
      "RAW_RX len=%u reference_prefix=%u fingerprint=",
      unsigned(captureBytes), unsigned(exampleMatches));
  const ReceivedPacketView view = Reference::receivedPacket(example.reference);
  appendPacket(view, example);
}

void resetWindow(uint32_t nowMs) {
  reportStartedMs = nowMs;
  sampleCount = addressHits = referenceHits = 0;
}

void reportFrame() {
  const CapturedFrame &frame = frames[frameHead];
  const ReceivedPacketView view = Reference::receivedPacket(frame.packet.reference);
  outputLength = snprintf(output, sizeof(output),
      "RF_FRAME seq=%lu t_us=%lu dropped=%lu reference_prefix=%u fingerprint=",
      (unsigned long)frame.sequence, (unsigned long)frame.timestampUs,
      (unsigned long)frame.dropped, unsigned(view.length != 0));
  appendPacket(view, frame.packet);
  frameHead = (frameHead + 1) % frameCapacity;
  --frameCount;
}

void reportStatus() {
  outputLength = snprintf(output, sizeof(output),
      "RF_STATUS capture=%u seq=%lu dropped=%lu t_us=%lu freq_mhz=2407\n",
      unsigned(capturing), (unsigned long)sequence, (unsigned long)dropped,
      (unsigned long)micros());
}

void readCommand(uint32_t nowMs) {
  for (unsigned i = 0; i < sizeof(command) && Serial.available(); ++i) {
    const char c = Serial.read();
    if (c == '\r') continue;
    if (c != '\n') {
      if (commandLength + 1 < sizeof(command) && c != '\0') command[commandLength++] = c;
      else commandOverflow = true;
      continue;
    }
    command[commandLength] = '\0';
    if (!commandOverflow && strcmp(command, "ID") == 0) {
      outputLength = snprintf(output, sizeof(output), "RF_ID role=rf2407 version=2 freq_mhz=2407\n");
    } else if (!commandOverflow && strcmp(command, "STATUS") == 0) {
      reportStatus();
    } else if (!commandOverflow && strcmp(command, "CAPTURE ON") == 0) {
      if (!capturing) {
        sequence = dropped = 0;
        capturing = true;
        resetWindow(nowMs);
      }
      reportStatus();
    } else if (!commandOverflow && strcmp(command, "CAPTURE OFF") == 0) {
      if (capturing) {
        capturing = false;
        draining = true;
        reportWindow(nowMs, true);
        resetWindow(nowMs);
      } else {
        reportStatus();
      }
    } else {
      outputLength = snprintf(output, sizeof(output), "RF_ERROR unknown_command\n");
    }
    commandLength = 0;
    commandOverflow = false;
    return;
  }
}

void serviceUsb() {
  const uint32_t nowMs = millis();
  if (!Serial) {
    capturing = draining = commandOverflow = false;
    commandLength = frameCount = outputSent = outputLength = 0;
    resetWindow(nowMs);
    return;
  }

  if (outputSent == outputLength) {
    outputSent = outputLength = 0;
    if (!draining) readCommand(nowMs);
    if (!outputLength) {
      if (draining && !frameCount) {
        draining = false;
        reportStatus();
      } else if (!draining && nowMs - reportStartedMs >= reportIntervalMs) {
        reportWindow(nowMs, capturing);
        resetWindow(nowMs);
      } else if (frameCount) {
        reportFrame();
      }
    }
  }

  const int available = Serial.availableForWrite();
  if (outputSent == outputLength || available <= 0) return;
  const size_t chunk = min<size_t>(size_t(available), outputLength - outputSent);
  outputSent += Serial.write(reinterpret_cast<const uint8_t *>(output + outputSent), chunk);
  Serial.flush();
}

void setup() {
  Serial.begin(usbBaud);
  delay(50);
  constexpr uint32_t clockMask = CLOCK_HFCLKSTAT_STATE_Msk | CLOCK_HFCLKSTAT_SRC_Msk;
  constexpr uint32_t runningCrystal =
      (CLOCK_HFCLKSTAT_STATE_Running << CLOCK_HFCLKSTAT_STATE_Pos) |
      (CLOCK_HFCLKSTAT_SRC_Xtal << CLOCK_HFCLKSTAT_SRC_Pos);
  if ((NRF_CLOCK->HFCLKSTAT & clockMask) != runningCrystal) {
    NRF_CLOCK->TASKS_HFCLKSTART = 1;
    while ((NRF_CLOCK->HFCLKSTAT & clockMask) != runningCrystal) {}
  }

  NRF_RADIO->POWER = 1;
  Reference::configureRadio();
  NRF_RADIO->PCNF1 = (NRF_RADIO->PCNF1 & ~(RADIO_PCNF1_MAXLEN_Msk | RADIO_PCNF1_STATLEN_Msk)) |
                     (captureBytes << RADIO_PCNF1_MAXLEN_Pos) |
                     (captureBytes << RADIO_PCNF1_STATLEN_Pos);
  NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk |
                      RADIO_SHORTS_END_DISABLE_Msk |
                      RADIO_SHORTS_DISABLED_RSSISTOP_Msk;
  reportStartedMs = millis();
  armReceiver();
}

void loop() {
  sampleSignal();
  receivePacket();
  serviceUsb();
}
