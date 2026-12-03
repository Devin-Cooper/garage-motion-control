#pragma once

#include <stdint.h>

#include "radio_owner.h"

// The only code that touches the nRF52840 RADIO registers. No interrupts are used: the
// role file's RadioOwner drives these functions from the main loop and never waits on them.
// Power-up only: waits for the crystal clock and powers the radio on. Loads no configuration;
// the owner loads one on first use.
void nrfRadioBegin();
// The register-level RadioHw for a RadioOwner. Every call returns at once.
RadioHw nrfRadioHw();
// Four bytes from the hardware random number generator, bias corrected. Waits for them, so
// it is for roleSetup() at power-up only.
uint32_t nrfRandom32();

// The fine clock: RTC2 counting the 32768 Hz low-frequency clock with no prescaler, extended by
// FineClock to microseconds (30.5 us resolution). RTC2 is used for nothing else; RTC0 and RTC1 (the
// RTOS tick, prescaled to 1024 Hz, which is why micros() steps by 976.6 us) are not touched.
// nrfFineClockBegin: once, from roleSetup, before anything reads the clock. A few register writes,
// no wait, no interrupt.
void nrfFineClockBegin();
// Microseconds, free-running 32-bit. Must be called at least once every 512 s; the loop calls it
// every pass.
uint32_t nrfFineMicros();
