#pragma once

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../radio_owner.h"

// ---- Fake radio hardware behind RadioHw (plain functions and static state) ----
// Time is fakehw::now, set by the test. Every call first brings the model up to that time,
// then is logged. Operations complete only when time is observed to have passed.
namespace fakehw {
enum Fn : uint8_t {
  LoadLight, LoadLink, StartTx, StartRx, Disable, Disabled, Ended, CrcOk, Rssi,
  CrystalRunning, ClockStopped, StartCrystal, PowerReset
};
enum Config : uint8_t { None, Light, Link };
enum Op : uint8_t { Idle, Tx, Rx, Stopping };
enum Xtal : uint8_t { Running, Starting, Stopped };

struct Call {
  Fn fn;
  uint32_t us;
  Config config;      // configuration loaded when the call was made
  bool hasBuffer;
  uint32_t hash;      // StartTx: FNV-1a of the bytes sent
};
static const size_t MaxCalls = 50000;
static Call calls[MaxCalls];
static size_t callCount;

static uint32_t now;
static Config config;
// Radio
static Op op;
static Config opConfig;
static uint32_t opStartUs;
static bool endedFlag;
static uint8_t *rxBuffer;
static uint32_t disableDelayUs, txDelayUs, rxDelayUs;
static bool stuck;  // nothing completes (no end, no disable) until powerReset
// Packet on the air, received by an armed RX rxDelayUs after the later of arming and injection
static bool packetWaiting;
static uint8_t packet[256];
static bool packetCrc;
static int8_t packetRssi;
static uint32_t packetAtUs;
static bool lastCrc;
static int8_t lastRssi;
// Completed operations
static uint32_t lightTxEnds, linkTxEnds, rxEnds;
static uint8_t lastLinkTx[256];
// Crystal
static Xtal xtal;
static uint32_t xtalStartUs, xtalStartDelayUs;
static uint32_t txWithoutCrystal;

static inline void clear() {
  callCount = 0;
  now = 0;
  config = None;
  op = Idle;
  opConfig = None;
  opStartUs = 0;
  endedFlag = false;
  rxBuffer = nullptr;
  disableDelayUs = 50;
  txDelayUs = 1700;
  rxDelayUs = 500;
  stuck = false;
  packetWaiting = false;
  memset(packet, 0, sizeof(packet));
  packetCrc = true;
  packetRssi = 0;
  packetAtUs = 0;
  lastCrc = false;
  lastRssi = 0;
  lightTxEnds = linkTxEnds = rxEnds = 0;
  memset(lastLinkTx, 0, sizeof(lastLinkTx));
  xtal = Running;
  xtalStartUs = 0;
  xtalStartDelayUs = 1000;
  txWithoutCrystal = 0;
}

static inline uint32_t fnv(const uint8_t *p, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
  return h;
}

static inline void update() {
  if (xtal == Starting && now - xtalStartUs >= xtalStartDelayUs) xtal = Running;
  if (stuck) return;
  switch (op) {
    case Idle:
      break;
    case Tx:
      if (now - opStartUs >= txDelayUs) {
        op = Idle;
        endedFlag = true;
        if (opConfig == Light) lightTxEnds++; else linkTxEnds++;
      }
      break;
    case Rx:
      if (packetWaiting) {
        const uint32_t from = static_cast<int32_t>(packetAtUs - opStartUs) > 0 ? packetAtUs : opStartUs;
        if (now - from >= rxDelayUs) {
          memcpy(rxBuffer, packet, static_cast<size_t>(packet[0]) + 1);
          lastCrc = packetCrc;
          lastRssi = packetRssi;
          packetWaiting = false;
          op = Idle;
          endedFlag = true;
          rxEnds++;
        }
      }
      break;
    case Stopping:
      if (now - opStartUs >= disableDelayUs) op = Idle;
      break;
  }
}

static inline void log(Fn fn, const uint8_t *buffer = nullptr, uint32_t hash = 0) {
  assert(callCount < MaxCalls);
  calls[callCount].fn = fn;
  calls[callCount].us = now;
  calls[callCount].config = config;
  calls[callCount].hasBuffer = buffer != nullptr;
  calls[callCount].hash = hash;
  callCount++;
}

// ---- RadioHw functions ----
static inline void loadLight() {
  update();
  log(LoadLight);
  assert(op == Idle);
  config = Light;
}
static inline void loadLink() {
  update();
  log(LoadLink);
  assert(op == Idle);
  config = Link;
}
static inline void startTx(const uint8_t *buffer) {
  update();
  assert(op == Idle);
  assert(config != None);
  const size_t n = config == Light ? 204 : static_cast<size_t>(buffer[0]) + 1;
  log(StartTx, buffer, fnv(buffer, n));
  if (config == Link) memcpy(lastLinkTx, buffer, n);
  if (xtal != Running) txWithoutCrystal++;
  op = Tx;
  opConfig = config;
  opStartUs = now;
  endedFlag = false;
}
static inline void startRx(uint8_t *buffer) {
  update();
  log(StartRx, buffer);
  assert(op == Idle);
  assert(config == Link);
  op = Rx;
  opConfig = config;
  opStartUs = now;
  endedFlag = false;
  rxBuffer = buffer;
}
static inline void disable() {
  update();
  log(Disable);
  if (op == Tx || op == Rx) {
    op = Stopping;
    opStartUs = now;
    endedFlag = false;
  }
}
static inline bool disabled() {
  update();
  log(Disabled);
  return op == Idle;
}
static inline bool ended() {
  update();
  log(Ended);
  return endedFlag;
}
static inline bool crcOk() {
  update();
  log(CrcOk);
  return lastCrc;
}
static inline int8_t rssi() {
  update();
  log(Rssi);
  return lastRssi;
}
static inline bool crystalRunning() {
  update();
  log(CrystalRunning);
  return xtal == Running;
}
static inline bool clockStopped() {
  update();
  log(ClockStopped);
  return xtal == Stopped;
}
static inline void startCrystal() {
  update();
  log(StartCrystal);
  if (xtal == Stopped) {
    xtal = Starting;
    xtalStartUs = now;
  }
}
static inline void powerReset() {
  update();
  log(PowerReset);
  op = Idle;
  config = None;
  endedFlag = false;
  stuck = false;
}

static inline RadioHw hw() {
  RadioHw h;
  h.loadLight = loadLight;
  h.loadLink = loadLink;
  h.startTx = startTx;
  h.startRx = startRx;
  h.disable = disable;
  h.disabled = disabled;
  h.ended = ended;
  h.crcOk = crcOk;
  h.rssi = rssi;
  h.crystalRunning = crystalRunning;
  h.clockStopped = clockStopped;
  h.startCrystal = startCrystal;
  h.powerReset = powerReset;
  return h;
}

// ---- Test controls ----
static inline void stopCrystal() { xtal = Stopped; }
static inline void inject(const uint8_t *payload, uint8_t length, bool crc, int8_t rssiValue) {
  packet[0] = length;
  memcpy(packet + 1, payload, length);
  packetCrc = crc;
  packetRssi = rssiValue;
  packetAtUs = now;
  packetWaiting = true;
}

// ---- Log queries ----
static inline size_t countFrom(size_t from, Fn fn) {
  size_t n = 0;
  for (size_t i = from; i < callCount; i++)
    if (calls[i].fn == fn) n++;
  return n;
}
// Index of the first call to fn at or after from, or callCount if none.
static inline size_t findFrom(size_t from, Fn fn) {
  for (size_t i = from; i < callCount; i++)
    if (calls[i].fn == fn) return i;
  return callCount;
}
// Index of the first transmit started in the light configuration at or after from.
static inline size_t findLightTx(size_t from) {
  for (size_t i = from; i < callCount; i++)
    if (calls[i].fn == StartTx && calls[i].config == Light) return i;
  return callCount;
}
}  // namespace fakehw
// ---- end fake radio hardware ----
