#pragma once

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../sequencer.h"

// ---- Fake radio (plain functions and static state matching RadioPort) ----
namespace fake {
struct Record {
  uint32_t startUs;
  uint32_t doneUs;
  uint8_t head[8];
  uint32_t hash;  // FNV-1a of the whole body; the first eight bytes alone do not vary by command
};
static const size_t MaxRecords = 2000;
static Record records[MaxRecords];
static size_t count;
static uint32_t nowUs;           // set by the test loop before each poll
static uint32_t doneDelayUs = 1000;
static bool busy;
static bool stuckNext;           // the next frame never reports done
static bool stuck;
static int resets;
static uint32_t lastResetUs;

static void clear() {
  count = 0;
  nowUs = 0;
  doneDelayUs = 1000;
  busy = stuckNext = stuck = false;
  resets = 0;
  lastResetUs = 0;
}
static void beginFrame(const uint8_t *body) {
  assert(!busy);
  assert(count < MaxRecords);
  records[count].startUs = nowUs;
  records[count].doneUs = 0;
  memcpy(records[count].head, body, 8);
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < RemoteFrame::BodyBytes; i++) h = (h ^ body[i]) * 16777619u;
  records[count].hash = h;
  count++;
  busy = true;
  stuck = stuckNext;
  stuckNext = false;
}
static bool frameDone() {
  if (!busy) return true;
  if (stuck) return false;
  if (nowUs - records[count - 1].startUs >= doneDelayUs) {
    busy = false;
    records[count - 1].doneUs = nowUs;
    return true;
  }
  return false;
}
static void reset() {
  resets++;
  lastResetUs = nowUs;
  busy = false;
  stuck = false;
}
static RadioPort port() {
  RadioPort p;
  p.beginFrame = beginFrame;
  p.frameDone = frameDone;
  p.reset = reset;
  return p;
}
}  // namespace fake
// ---- end fake radio ----
