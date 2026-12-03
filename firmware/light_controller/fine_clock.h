#pragma once
// A microsecond clock built from a free-running 24-bit counter at 32768 Hz (on the board, RTC2's
// COUNTER). Pure: the caller reads the counter and passes it in.
//
// Each read adds the counter's advance since the previous read (taken modulo 2^24) to a 64-bit
// count, so the counter must be read at least once per wrap (2^24 / 32768 = 512 s); the main loop
// reads it every pass. The count is converted with integer arithmetic (ticks * 15625 / 512 is
// ticks * 1,000,000 / 32768 exactly) and returned as its low 32 bits, so unsigned differences of
// two results are right across the 32-bit wrap (every 71.6 minutes). Resolution: 30.5 us.

#include <stdint.h>

class FineClock {
 public:
  static constexpr uint32_t CounterMask = 0xFFFFFF;

  // The first call starts the count at that counter value.
  uint32_t micros(uint32_t counter) {
    counter &= CounterMask;
    if (!started_) {
      started_ = true;
      ticks_ = counter;
    } else {
      ticks_ += (counter - last_) & CounterMask;
    }
    last_ = counter;
    return static_cast<uint32_t>(ticks_ * 15625u / 512u);
  }

 private:
  uint64_t ticks_ = 0;
  uint32_t last_ = 0;
  bool started_ = false;
};
