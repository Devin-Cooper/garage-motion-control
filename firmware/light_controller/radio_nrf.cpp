#include <Arduino.h>
#include <nrf.h>

#include "radio_nrf.h"
#include "fine_clock.h"
#include "remote_config.h"
#include "remote_frame.h"

namespace {

uint8_t reverseBits(uint8_t v) {
  v = static_cast<uint8_t>((v >> 4) | (v << 4));
  v = static_cast<uint8_t>(((v & 0xCC) >> 2) | ((v & 0x33) << 2));
  return static_cast<uint8_t>(((v & 0xAA) >> 1) | ((v & 0x55) << 1));
}

// An operation (TXEN or RXEN) has been started since the last power reset. Until one has,
// the radio is idle in DISABLED and EVENTS_DISABLED may never have been set.
bool opStarted = false;

// ---- Configurations. Each writes every register either configuration uses, so neither
// depends on what the other left behind. Called only with the radio disabled. ----

// The light remote: 1 Mbit/s on the remote's channel (2407 MHz), 16-bit preamble, the remote's
// address sent as written (both from remote_config.h), a static 204-byte body, no length field,
// whitening or hardware CRC. These values are the proven transmit path and must not change.
// Deliberate differences from the proven bench transmit sketch: EVENTS_READY is not cleared
// per frame (nothing reads it), and SHORTS and the address are written here rather than per
// frame, because there is no wake packet with a different address in between.
// RXADDRESSES, CRCPOLY and CRCINIT are not used by a light transmit; they are written with
// their power-on values only because the link configuration changes them.
void loadLight() {
  const uint8_t *address = RemoteConfig::Address;
  NRF_RADIO->MODE = RADIO_MODE_MODE_Nrf_1Mbit << RADIO_MODE_MODE_Pos;
  NRF_RADIO->FREQUENCY = RemoteConfig::RadioChannel;
  NRF_RADIO->TXPOWER = RADIO_TXPOWER_TXPOWER_Pos8dBm << RADIO_TXPOWER_TXPOWER_Pos;
  NRF_RADIO->PCNF0 = RADIO_PCNF0_PLEN_16bit << RADIO_PCNF0_PLEN_Pos;
  NRF_RADIO->PCNF1 = (static_cast<uint32_t>(RemoteFrame::BodyBytes) << RADIO_PCNF1_MAXLEN_Pos) |
                     (static_cast<uint32_t>(RemoteFrame::BodyBytes) << RADIO_PCNF1_STATLEN_Pos) |
                     (4UL << RADIO_PCNF1_BALEN_Pos) | (RADIO_PCNF1_ENDIAN_Big << RADIO_PCNF1_ENDIAN_Pos) |
                     (RADIO_PCNF1_WHITEEN_Disabled << RADIO_PCNF1_WHITEEN_Pos);
  NRF_RADIO->CRCCNF = RADIO_CRCCNF_LEN_Disabled << RADIO_CRCCNF_LEN_Pos;
  NRF_RADIO->CRCPOLY = 0;
  NRF_RADIO->CRCINIT = 0;
  NRF_RADIO->BASE0 = static_cast<uint32_t>(reverseBits(address[0])) |
                     (static_cast<uint32_t>(reverseBits(address[1])) << 8) |
                     (static_cast<uint32_t>(reverseBits(address[2])) << 16) |
                     (static_cast<uint32_t>(reverseBits(address[3])) << 24);
  NRF_RADIO->PREFIX0 = reverseBits(address[4]);
  NRF_RADIO->TXADDRESS = 0;
  NRF_RADIO->RXADDRESSES = 0;
  NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk;
}

// The link: 1 Mbit/s on 2476 MHz, 8-bit preamble, +8 dBm, logical address 0, an 8-bit length
// field and up to 255 payload bytes, 24-bit hardware CRC over address and payload.
// The address is base bytes 47 4D 4C 4B and prefix 31 ("GMLK1"). With little-endian bit order
// the radio sends the BALEN base bytes from the least significant byte of BASE0, then the
// prefix byte, so BASE0 = 0x4B4C4D47 and PREFIX0 = 0x31 put 47 4D 4C 4B 31 on the air in that
// order. Both boards run this code, so they always agree.
// The RSSI shorts sample the signal strength from the address match to the end of a
// reception; they are harmless on a transmit.
void loadLink() {
  NRF_RADIO->MODE = RADIO_MODE_MODE_Nrf_1Mbit << RADIO_MODE_MODE_Pos;
  NRF_RADIO->FREQUENCY = 76;
  NRF_RADIO->TXPOWER = RADIO_TXPOWER_TXPOWER_Pos8dBm << RADIO_TXPOWER_TXPOWER_Pos;
  NRF_RADIO->PCNF0 = (8UL << RADIO_PCNF0_LFLEN_Pos) | (0UL << RADIO_PCNF0_S0LEN_Pos) |
                     (0UL << RADIO_PCNF0_S1LEN_Pos) | (RADIO_PCNF0_PLEN_8bit << RADIO_PCNF0_PLEN_Pos);
  NRF_RADIO->PCNF1 = (255UL << RADIO_PCNF1_MAXLEN_Pos) | (0UL << RADIO_PCNF1_STATLEN_Pos) |
                     (4UL << RADIO_PCNF1_BALEN_Pos) | (RADIO_PCNF1_ENDIAN_Little << RADIO_PCNF1_ENDIAN_Pos) |
                     (RADIO_PCNF1_WHITEEN_Disabled << RADIO_PCNF1_WHITEEN_Pos);
  NRF_RADIO->CRCCNF = (RADIO_CRCCNF_LEN_Three << RADIO_CRCCNF_LEN_Pos) |
                      (RADIO_CRCCNF_SKIPADDR_Include << RADIO_CRCCNF_SKIPADDR_Pos);
  NRF_RADIO->CRCPOLY = 0x00065B;
  NRF_RADIO->CRCINIT = 0x555555;
  NRF_RADIO->BASE0 = 0x4B4C4D47;
  NRF_RADIO->PREFIX0 = 0x31;
  NRF_RADIO->TXADDRESS = 0;
  NRF_RADIO->RXADDRESSES = 1;
  NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk |
                      RADIO_SHORTS_ADDRESS_RSSISTART_Msk | RADIO_SHORTS_DISABLED_RSSISTOP_Msk;
}

// ---- Operations. With READY_START and END_DISABLE the radio returns to DISABLED by itself
// after one packet, so completion is EVENTS_DISABLED. ----

void startTx(const uint8_t *buffer) {
  NRF_RADIO->PACKETPTR = reinterpret_cast<uint32_t>(buffer);
  NRF_RADIO->EVENTS_END = 0;
  NRF_RADIO->EVENTS_DISABLED = 0;
  opStarted = true;
  NRF_RADIO->TASKS_TXEN = 1;
}

void startRx(uint8_t *buffer) {
  NRF_RADIO->PACKETPTR = reinterpret_cast<uint32_t>(buffer);
  NRF_RADIO->EVENTS_END = 0;
  NRF_RADIO->EVENTS_DISABLED = 0;
  opStarted = true;
  NRF_RADIO->TASKS_RXEN = 1;
}

// STATE is not read: it lags a task that was just triggered.
bool disabled() { return !opStarted || NRF_RADIO->EVENTS_DISABLED != 0; }

// Stops an operation still in progress. EVENTS_DISABLED was cleared when it started and is
// still clear here, so the radio reaching DISABLED is what sets it; it is not cleared again,
// which could lose an event set by a packet finishing at this very moment. EVENTS_END is
// cleared so that an operation cut short does not read as ended. With nothing in progress
// this does nothing and disabled() stays true.
void disable() {
  if (disabled()) return;
  NRF_RADIO->EVENTS_END = 0;
  NRF_RADIO->TASKS_DISABLE = 1;
}

bool ended() { return NRF_RADIO->EVENTS_END != 0; }

bool crcOk() {
  return (NRF_RADIO->CRCSTATUS & RADIO_CRCSTATUS_CRCSTATUS_Msk) ==
         (RADIO_CRCSTATUS_CRCSTATUS_CRCOk << RADIO_CRCSTATUS_CRCSTATUS_Pos);
}

// RSSISAMPLE holds the magnitude of a negative dBm figure (0 to 127).
int8_t rssi() { return static_cast<int8_t>(-static_cast<int>(NRF_RADIO->RSSISAMPLE & RADIO_RSSISAMPLE_RSSISAMPLE_Msk)); }

constexpr uint32_t HfclkMask = CLOCK_HFCLKSTAT_STATE_Msk | CLOCK_HFCLKSTAT_SRC_Msk;
constexpr uint32_t HfclkXtalRunning = (CLOCK_HFCLKSTAT_STATE_Running << CLOCK_HFCLKSTAT_STATE_Pos) |
                                      (CLOCK_HFCLKSTAT_SRC_Xtal << CLOCK_HFCLKSTAT_SRC_Pos);

// One register read, cheap enough for every frame.
bool crystalRunning() { return (NRF_CLOCK->HFCLKSTAT & HfclkMask) == HfclkXtalRunning; }

bool clockStopped() {
  return (NRF_CLOCK->HFCLKSTAT & CLOCK_HFCLKSTAT_STATE_Msk) !=
         (CLOCK_HFCLKSTAT_STATE_Running << CLOCK_HFCLKSTAT_STATE_Pos);
}

// Re-triggering while the crystal is already starting is harmless, and it recovers a
// start that USB cancelled (TinyUSB starts the clock on VBUS detect and stops it on removal).
void startCrystal() {
  NRF_CLOCK->EVENTS_HFCLKSTARTED = 0;
  NRF_CLOCK->TASKS_HFCLKSTART = 1;
}

// Returns every radio register to its power-on value, events included, and leaves the radio
// disabled. The owner loads a configuration afterwards.
void powerReset() {
  NRF_RADIO->POWER = 0;
  NRF_RADIO->POWER = 1;
  opStarted = false;
}

}  // namespace

void nrfRadioBegin() {
  startCrystal();
  while (!crystalRunning()) {
  }
  NRF_RADIO->POWER = 1;
}

RadioHw nrfRadioHw() {
  RadioHw hw;
  hw.loadLight = loadLight;
  hw.loadLink = loadLink;
  hw.startTx = startTx;
  hw.startRx = startRx;
  hw.disable = disable;
  hw.disabled = disabled;
  hw.ended = ended;
  hw.crcOk = crcOk;
  hw.rssi = rssi;
  hw.crystalRunning = crystalRunning;
  hw.clockStopped = clockStopped;
  hw.startCrystal = startCrystal;
  hw.powerReset = powerReset;
  return hw;
}

uint32_t nrfRandom32() {
  NRF_RNG->CONFIG = RNG_CONFIG_DERCEN_Enabled << RNG_CONFIG_DERCEN_Pos;
  NRF_RNG->EVENTS_VALRDY = 0;
  NRF_RNG->TASKS_START = 1;
  uint32_t value = 0;
  for (int i = 0; i < 4; ++i) {
    while (NRF_RNG->EVENTS_VALRDY == 0) {
    }
    NRF_RNG->EVENTS_VALRDY = 0;
    value = (value << 8) | (NRF_RNG->VALUE & RNG_VALUE_VALUE_Msk);
  }
  NRF_RNG->TASKS_STOP = 1;
  return value;
}

// RTC2 runs from the low-frequency clock. The core's init() (cores/nRF5/wiring.c) selects its source
// (the internal RC oscillator on this variant: USE_LFRC in variant/variant.h) and starts it with
// TASKS_LFCLKSTART before setup() runs, and the RTOS tick on RTC1 depends on it, so it is running
// here and stays running. Nothing else in the core, its libraries or this sketch uses RTC2.
// The PRESCALER write right after TASKS_STOP is safe from a cold reset, because RTC2 is then
// already stopped with prescaler 0. If a bootloader ever left RTC2 running, the prescaler write
// could be ignored and the result would be a slow fine clock, not a wrong action.
void nrfFineClockBegin() {
  NRF_RTC2->TASKS_STOP = 1;
  NRF_RTC2->INTENCLR = 0xFFFFFFFFu;
  NRF_RTC2->EVTENCLR = 0xFFFFFFFFu;
  NRF_RTC2->PRESCALER = 0;
  NRF_RTC2->TASKS_CLEAR = 1;
  NRF_RTC2->TASKS_START = 1;
}

uint32_t nrfFineMicros() {
  static FineClock clock;
  return clock.micros(NRF_RTC2->COUNTER);
}
