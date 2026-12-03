#pragma once

#include <stddef.h>
#include <stdint.h>

#include "light_machine.h"

struct Rgb {
  uint8_t r, g, b;
};

inline bool operator==(Rgb a, Rgb b) { return a.r == b.r && a.g == b.g && a.b == b.b; }

inline Rgb statusColour(LightState state, bool radarHealthy, bool extended, uint32_t nowMs) {
  const Rgb dark = {0, 0, 0}, red = {127, 0, 0};
  Rgb colour = dark;
  switch (state) {
    case LightState::Booting: colour = {127, 127, 127}; break;
    case LightState::Off: colour = {0, 127, 0}; break;
    case LightState::Bright: colour = {0, 0, 127}; break;
    case LightState::Dim: colour = {127, 127, 0}; break;
    case LightState::Jp: colour = {127, 0, 127}; break;
    case LightState::ShuttingDown:
    case LightState::ShuttingDownThenJp:
    case LightState::Settling: colour = {127, 64, 0}; break;
    case LightState::Lockout:
    case LightState::LockoutWait: colour = red; break;
    case LightState::Paused: colour = {0, 127, 127}; break;
    case LightState::Count: break;
  }
  if (!radarHealthy) {
    if ((nowMs / 250) % 2 == 0) return colour;
    return colour == red ? dark : red;
  }
  if (extended) return (nowMs / 1000) % 2 == 0 ? colour : dark;
  return colour;
}
