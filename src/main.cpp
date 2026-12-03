#include <Arduino.h>
#include <TFT_eSPI.h>
#include <driver/uart.h>

#include "radar.h"
#include "radar_control.h"
#include "relay.h"

namespace {
constexpr uint8_t ResetButton = 0;
constexpr int RadarTx = 25;
constexpr uint32_t LinkTimeoutMs = 2500;
constexpr uint32_t RangeTimeoutMs = 1500;

struct RadarInput {
  HardwareSerial &port;
  const int rxPin;
  const int initialTxPin;
  const uart_port_t uart;
  const uint32_t baud;
  const char *pinName;
  RadarParser parser;

  RadarInput(HardwareSerial &serial, uart_port_t uartNumber, int rx, int tx, uint32_t speed,
             const char *name)
      : port(serial), rxPin(rx), initialTxPin(tx), uart(uartNumber), baud(speed), pinName(name) {}

  void begin() {
    port.begin(baud, SERIAL_8N1, rxPin, initialTxPin);
    pinMode(rxPin, INPUT_PULLUP);
  }
};

RadarInput modern(Serial1, UART_NUM_1, 32, RadarTx, 115200, "OT1");
RadarInput legacy(Serial2, UART_NUM_2, 33, 26, 256000, "OT2");
RadarInput *activeInput = nullptr;

TFT_eSPI display;
TFT_eSprite screen(&display);
bool spriteReady = false;
RadarReport reading;
uint32_t lastReportAt = 0;
uint32_t lastRangeAt = 0;
uint32_t sessionStartedAt = 0;
uint32_t detections = 0;

bool rangeAvailable(uint32_t now) {
  return activeInput && reading.present && reading.hasRange &&
         now - lastRangeAt < RangeTimeoutMs;
}

void logReading(const char *event, uint32_t now) {
  char range[6] = {};
  if (rangeAvailable(now)) {
    snprintf(range, sizeof(range), "%u", static_cast<unsigned>(reading.rangeCm));
  }
  char csv[145];
  int used = snprintf(csv, sizeof(csv), "%lu,%s,%s,%s,%lu,%s",
                      static_cast<unsigned long>(now - sessionStartedAt), event,
                      activeInput ? (reading.present ? "1" : "0") : "", range,
                      static_cast<unsigned long>(detections), activeInput ? activeInput->pinName : "");
  for (size_t gate = 0; gate < RadarGateCount; ++gate) {
    int added;
    if (activeInput && reading.hasEnergy) {
      added = snprintf(csv + used, sizeof(csv) - used, ",%u",
                       static_cast<unsigned>(reading.energy[gate]));
    } else {
      added = snprintf(csv + used, sizeof(csv) - used, ",");
    }
    used += added;
  }
  Serial.println(csv);
  recordForRelay(csv);
}

void resetCount(uint32_t now) {
  sessionStartedAt = now;
  detections = 0;
  logReading("reset", now);
}

void pollRemoteCommand(uint32_t now) {
  RelayCommand command;
  if (!nextRelayCommand(command)) {
    return;
  }
  RadarAction action;
  char result[600];
  if (!parseRadarAction(command.action, action)) {
    snprintf(result, sizeof(result), "error invalid command");
  } else if (action.operation == RadarOperation::ResetCount) {
    resetCount(now);
    snprintf(result, sizeof(result), "ok count reset");
  } else if (!activeInput) {
    snprintf(result, sizeof(result), "error no radar reports; check sensor power and output wires");
  } else if (uart_set_pin(activeInput->uart, RadarTx, UART_PIN_NO_CHANGE,
                          UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
    snprintf(result, sizeof(result), "error could not route radar TX");
  } else {
    controlRadar(activeInput->port, action, result, sizeof(result));
    activeInput->parser = {};
    lastReportAt = millis();
    logReading("config", lastReportAt);
  }
  finishRelayCommand(command, result);
}

void pollRadar(RadarInput &input, uint32_t now) {
  RadarReport report;
  // Limit work per pass so UI and timers keep running even on a noisy input.
  for (int i = 0; i < 256 && input.port.available(); ++i) {
    if (!input.parser.push(static_cast<uint8_t>(input.port.read()), report)) {
      continue;
    }
    if (activeInput != &input && (activeInput || !report.hasPresence)) {
      continue;
    }

    const bool linkAcquired = activeInput == nullptr;
    const bool wasPresent = reading.present;
    activeInput = &input;
    lastReportAt = now;
    if (report.hasPresence) {
      reading.present = report.present;
      if (!reading.present || !wasPresent) {
        reading.hasRange = false;
      }
      reading.hasEnergy = report.hasEnergy;
    }
    if (report.hasRange && reading.present) {
      reading.rangeCm = report.rangeCm;
      reading.hasRange = true;
      lastRangeAt = now;
    }
    if (report.hasEnergy) {
      memcpy(reading.energy, report.energy, sizeof(reading.energy));
    }

    if (linkAcquired) {
      logReading("link_up", now);
    } else if (reading.present != wasPresent) {
      if (reading.present) {
        ++detections;
      }
      logReading(reading.present ? "detected" : "cleared", now);
    }
  }
}

void pollReset(uint32_t now) {
  static bool lastRaw = HIGH;
  static bool stable = HIGH;
  static uint32_t changedAt = 0;
  const bool raw = digitalRead(ResetButton);
  if (raw != lastRaw) {
    lastRaw = raw;
    changedAt = now;
  }
  if (raw != stable && now - changedAt >= 30) {
    stable = raw;
    if (stable == LOW) {
      resetCount(now);
    }
  }
}

template <typename Canvas>
void drawScreen(Canvas &canvas, uint32_t now) {
  constexpr uint16_t background = TFT_BLACK;
  constexpr uint16_t muted = TFT_LIGHTGREY;
  canvas.fillScreen(background);
  canvas.setTextSize(1);
  canvas.setTextColor(muted, background);
  canvas.drawString("LD2420", 10, 5, 2);
  canvas.drawRightString(relayStatus(), 230, 5, 2);
  canvas.drawFastHLine(10, 23, 220, TFT_DARKGREY);

  const char *status = "NO DATA";
  uint16_t statusColor = TFT_ORANGE;
  if (activeInput) {
    status = reading.present ? "PRESENT" : "CLEAR";
    statusColor = reading.present ? TFT_YELLOW : TFT_GREEN;
  }
  canvas.setTextColor(statusColor, background);
  canvas.setTextSize(2);
  canvas.drawString(status, 10, 28, 2);
  canvas.setTextSize(1);
  canvas.setTextColor(TFT_WHITE, background);

  char line[40];
  if (rangeAvailable(now)) {
    snprintf(line, sizeof(line), "Range  %u cm", static_cast<unsigned>(reading.rangeCm));
  } else {
    snprintf(line, sizeof(line), "Range  --");
  }
  canvas.drawString(line, 10, 62, 2);
  snprintf(line, sizeof(line), "Detections  %lu", static_cast<unsigned long>(detections));
  canvas.drawString(line, 10, 79, 2);

  if (activeInput && reading.hasEnergy) {
    size_t peakGate = 0;
    for (size_t gate = 1; gate < RadarGateCount; ++gate) {
      if (reading.energy[gate] > reading.energy[peakGate]) {
        peakGate = gate;
      }
    }
    snprintf(line, sizeof(line), "Peak energy  G%u / %u", static_cast<unsigned>(peakGate),
             static_cast<unsigned>(reading.energy[peakGate]));
    canvas.drawString(line, 10, 96, 2);
  } else if (activeInput) {
    canvas.drawString("Simple reports", 10, 96, 2);
  }

  canvas.drawFastHLine(10, 114, 220, TFT_DARKGREY);
  canvas.setTextColor(muted, background);
  canvas.drawString("BOOT resets count", 10, 116, 2);
  snprintf(line, sizeof(line), "%lu s", static_cast<unsigned long>((now - sessionStartedAt) / 1000));
  canvas.drawRightString(line, 230, 116, 2);
}
}

void setup() {
  Serial.setRxBufferSize(4096);
  Serial.begin(115200);
  Serial.print("elapsed_ms,event,present,range_cm,detections,uart");
  for (size_t gate = 0; gate < RadarGateCount; ++gate) {
    Serial.printf(",g%u", static_cast<unsigned>(gate));
  }
  Serial.println();

  pinMode(ResetButton, INPUT_PULLUP);
  display.init();
  display.setRotation(1);
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, TFT_BACKLIGHT_ON);
  screen.setColorDepth(8);
  spriteReady = screen.createSprite(display.width(), display.height()) != nullptr;

  modern.begin();
  legacy.begin();
  sessionStartedAt = millis();
  startRelay();
}

void loop() {
  static uint32_t lastDrawAt = 0;
  static uint32_t lastLogAt = 0;
  const uint32_t now = millis();

  if (activeInput && now - lastReportAt >= LinkTimeoutMs) {
    activeInput = nullptr;
    reading = {};
    logReading("link_lost", now);
  }
  pollRadar(modern, now);
  pollRadar(legacy, now);
  pollReset(now);
  pollProvisioning();

  if (now - lastLogAt >= 1000) {
    lastLogAt = now;
    logReading("sample", now);
  }
  if (now - lastDrawAt >= 200) {
    lastDrawAt = now;
    if (spriteReady) {
      drawScreen(screen, now);
      screen.pushSprite(0, 0);
    } else {
      drawScreen(display, now);
    }
  }
  pollRemoteCommand(now);
  delay(2);
}
