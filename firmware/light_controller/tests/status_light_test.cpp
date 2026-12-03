#include <assert.h>
#include <stdio.h>

#include "../light_machine.h"
#include "../status_light.h"

static const Rgb White = {127, 127, 127}, Green = {0, 127, 0}, Blue = {0, 0, 127}, Yellow = {127, 127, 0},
                 Magenta = {127, 0, 127}, Orange = {127, 64, 0}, Red = {127, 0, 0}, Cyan = {0, 127, 127},
                 Dark = {0, 0, 0};

static void state_colours() {
  assert(statusColour(LightState::Booting, true, false, 0) == White);
  assert(statusColour(LightState::Off, true, false, 0) == Green);
  assert(statusColour(LightState::Bright, true, false, 0) == Blue);
  assert(statusColour(LightState::Dim, true, false, 0) == Yellow);
  assert(statusColour(LightState::Jp, true, false, 0) == Magenta);
  assert(statusColour(LightState::ShuttingDown, true, false, 0) == Orange);
  assert(statusColour(LightState::ShuttingDownThenJp, true, false, 0) == Orange);
  assert(statusColour(LightState::Settling, true, false, 0) == Orange);
  assert(statusColour(LightState::Lockout, true, false, 0) == Red);
  assert(statusColour(LightState::LockoutWait, true, false, 0) == Red);
  assert(statusColour(LightState::Paused, true, false, 0) == Cyan);
  assert(statusColour(LightState::Count, true, false, 0) == Dark);
  assert(!(White == Green));
  assert(!(Rgb{1, 2, 3} == Rgb{1, 2, 4}));
  assert(!(Rgb{1, 2, 3} == Rgb{1, 3, 3}));
  assert(!(Rgb{1, 2, 3} == Rgb{0, 2, 3}));
}

static void extended_blink() {
  assert(statusColour(LightState::Dim, true, true, 0) == Yellow);
  assert(statusColour(LightState::Dim, true, true, 999) == Yellow);
  assert(statusColour(LightState::Dim, true, true, 1000) == Dark);
  assert(statusColour(LightState::Dim, true, true, 1999) == Dark);
  assert(statusColour(LightState::Dim, true, true, 2000) == Yellow);
}

static void radar_overlay() {
  const uint32_t times[5] = {0, 249, 250, 499, 500};
  const bool normal[5] = {true, true, false, false, true};
  for (int k = 0; k < 5; k++) {
    assert(statusColour(LightState::Bright, false, false, times[k]) == (normal[k] ? Blue : Red));
    assert(statusColour(LightState::Lockout, false, false, times[k]) == (normal[k] ? Red : Dark));
  }
}

static void overlay_wins() {
  // extended would be dark at 1000 ms, but radar blink (1000/250 = 4, even) shows the state colour
  assert(statusColour(LightState::Dim, false, true, 1000) == Yellow);
  // extended would show the colour at 250 ms, radar blink shows red
  assert(statusColour(LightState::Dim, false, true, 250) == Red);
}

int main() {
  state_colours();
  extended_blink();
  radar_overlay();
  overlay_wins();
  puts("status_light ok");
  return 0;
}
