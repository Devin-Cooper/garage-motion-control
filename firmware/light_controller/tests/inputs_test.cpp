#include <assert.h>
#include <stdio.h>

#include "../light_machine.h"
#include "../inputs.h"

using Edge = Debouncer::Edge;

static void debounce() {
  Debouncer d(false, 0);
  assert(d.update(true, 100) == Edge::None);
  assert(d.update(true, 134) == Edge::None);
  assert(!d.level());
  assert(d.update(true, 135) == Edge::Activated);
  assert(d.level());
  assert(d.update(true, 200) == Edge::None);
  assert(d.update(false, 300) == Edge::None);
  assert(d.update(false, 334) == Edge::None);
  assert(d.update(false, 335) == Edge::Released);
  assert(!d.level());
}

static void initial_level_no_edge() {
  Debouncer d(true, 0);
  assert(d.level());
  for (uint32_t t = 0; t < 1000; t += 10) assert(d.update(true, t) == Edge::None);
}

static void jp_held_and_bounce() {
  Debouncer d(false, 0);
  int activated = 0, released = 0;
  uint32_t t = 0;
  auto step = [&](bool raw) {
    Edge e = d.update(raw, t);
    if (e == Edge::Activated) activated++;
    if (e == Edge::Released) released++;
  };
  for (t = 0; t <= 5000; t++) step(!(t >= 2000 && t < 2020));
  assert(activated == 1);
  assert(released == 0);
  for (; t < 5100; t++) step(false);
  assert(released == 1);
  for (; t < 5200; t++) step(true);
  assert(activated == 2);
}

static void rollover() {
  const uint32_t base = 0xFFFFFFF0u;
  Debouncer d(false, base);
  assert(d.update(true, base + 5) == Edge::None);
  assert(d.update(true, base + 39) == Edge::None);
  assert(d.update(true, base + 40) == Edge::Activated);  // wraps to 24
  assert(d.update(false, base + 50) == Edge::None);
  assert(d.update(false, base + 84) == Edge::None);
  assert(d.update(false, base + 85) == Edge::Released);
}

// JP held at power-up: the debouncer starts pressed, so holding it never raises JpPressed. Only a
// release that settles for SettleMs followed by a fresh press counts.
static void held_at_boot_is_not_a_press() {
  Debouncer d(true, 0);
  for (uint32_t t = 0; t <= 2000; t++) assert(d.update(true, t) == Edge::None);
  assert(d.update(false, 2001) == Edge::None);
  assert(d.update(false, 2001 + Debouncer::SettleMs - 1) == Edge::None);
  assert(d.update(false, 2001 + Debouncer::SettleMs) == Edge::Released);
  assert(d.update(true, 2100) == Edge::None);
  assert(d.update(true, 2100 + Debouncer::SettleMs - 1) == Edge::None);
  assert(d.update(true, 2100 + Debouncer::SettleMs) == Edge::Activated);

  Debouncer brief(true, 0);  // a release shorter than SettleMs is not a release, so no press follows
  for (uint32_t t = 0; t < 500; t++) assert(brief.update(true, t) == Edge::None);
  for (uint32_t t = 500; t < 500 + Debouncer::SettleMs - 1; t++) assert(brief.update(false, t) == Edge::None);
  for (uint32_t t = 600; t < 2000; t++) assert(brief.update(true, t) == Edge::None);
}

static void queue_order_and_overflow() {
  EventQueue q;
  LightEvent e;
  assert(!q.pop(e));
  const LightEvent in[8] = {LightEvent::JpPressed,       LightEvent::BypassToNormal, LightEvent::BypassToExtended,
                            LightEvent::SequenceDone,    LightEvent::Resume,         LightEvent::JpPressed,
                            LightEvent::BypassToNormal,  LightEvent::Resume};
  for (int k = 0; k < 8; k++) assert(q.push(in[k]));
  assert(!q.push(LightEvent::SequenceDone));
  assert(q.dropped() == 1);
  for (int k = 0; k < 8; k++) {
    assert(q.pop(e));
    assert(e == in[k]);
  }
  assert(!q.pop(e));
  assert(q.push(LightEvent::Resume));
  assert(q.pop(e) && e == LightEvent::Resume);
}

int main() {
  debounce();
  initial_level_no_edge();
  jp_held_and_bounce();
  rollover();
  held_at_boot_is_not_a_press();
  queue_order_and_overflow();
  puts("inputs ok");
  return 0;
}
