#include <Arduino.h>
#include "radar_service.h"
#include <radar_control.h>

bool RadarService::begin(int ot1, int ot2, int tx) {
  ot1_ = ot1;
  ot2_ = ot2;
  tx_ = tx;
  actions_ = xQueueCreate(1, sizeof(RadarAction));
  snapshots_ = xQueueCreate(1, sizeof(RadarScan));
  results_ = xQueueCreate(1, sizeof(uint8_t));
  reports_ = xQueueCreate(16, sizeof(RadarReport));
  return actions_ && snapshots_ && results_ && reports_ &&
         xTaskCreate(worker, "LD2420", 1024, this, TASK_PRIO_LOW, nullptr) == pdPASS;
}

bool RadarService::request(const RadarAction &action) {
  if (busy_ || !actions_ || xQueueSend(actions_, &action, 0) != pdPASS) return false;
  busy_ = true;
  return true;
}

void RadarService::snapshot(RadarScan &scan) {
  if (snapshots_) xQueueReceive(snapshots_, &scan, 0);
}

bool RadarService::nextReport(RadarReport &report) {
  return reports_ && xQueueReceive(reports_, &report, 0) == pdPASS;
}

const char *RadarService::result() {
  uint8_t ready;
  return results_ && xQueuePeek(results_, &ready, 0) == pdPASS ? response_ : nullptr;
}

void RadarService::acknowledge() {
  uint8_t ready;
  xQueueReceive(results_, &ready, 0);
  busy_ = false;
}

void RadarService::worker(void *arg) {
  static_cast<RadarService *>(arg)->run();
}

void RadarService::route(bool ot2) {
  // Serial1 owns UARTE0. The core's end() stops both DMA directions,
  // disconnects PSEL, clears the RX ring and releases its TX semaphore.
  if (Serial1) Serial1.end();
  Serial1.setPins(ot2 ? ot2_ : ot1_, tx_);
  Serial1.begin(ot2 ? 250000 : 115200);
  if (ot2) {
    // Adafruit 1.7.0 rounds begin(256000) up to 460800. 16 MHz NCO
    // increment, rounded to 0x1000, for nominal 256000 bits/s.
    NRF_UARTE0->BAUDRATE = 0x04189000;
  }
}

void RadarService::run() {
  pinMode(ot1_, INPUT_PULLUP);
  pinMode(ot2_, INPUT_PULLUP);
  digitalWrite(tx_, HIGH);
  pinMode(tx_, OUTPUT);
  RadarScan scan;
  RadarParser parser;
  route(false);
  scan.scanAt = millis();
  for (;;) {
    uint32_t now = millis();
    bool publish = false;
    for (int n = 0; n < 256 && Serial1.available(); ++n) {
      RadarReport report;
      if (parser.push(Serial1.read(), report)) {
        if (xQueueSend(reports_, &report, 0) != pdPASS) ++scan.droppedReports;
        scan.accept(report, now);
        publish = true;
      }
    }
    if (scan.advance(now)) {
      route(scan.ot2);
      parser = {};
      publish = true;
    }
    RadarAction action;
    if (xQueueReceive(actions_, &action, 0) == pdPASS) {
      if (scan.locked) {
        controlRadar(Serial1, action, response_, sizeof(response_));
        Serial1.flush();
        parser = {};
        scan.reacquire(millis());
        publish = true;
      } else {
        snprintf(response_, sizeof(response_), "error no locked radar stream");
      }
      uint8_t ready = 1;
      xQueueOverwrite(results_, &ready);
    }
    if (publish) xQueueOverwrite(snapshots_, &scan);
    vTaskDelay(1);
  }
}
