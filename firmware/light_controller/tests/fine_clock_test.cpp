#include <assert.h>
#include <stdio.h>

#include "../fine_clock.h"

// 32768 counts are exactly one second, from any starting count.
static void rate_is_one_second_per_32768_counts() {
  FineClock c;
  const uint32_t start = c.micros(1000);
  assert(c.micros(1000 + 32768) - start == 1000000u);
  assert(c.micros(1000 + 2 * 32768) - start == 2000000u);
  FineClock d;
  const uint32_t t0 = d.micros(0);
  assert(d.micros(1) - t0 == 30u);  // one count is 30.52 us, truncated
  assert(d.micros(2) - t0 == 61u);
  assert(d.micros(512) - t0 == 15625u);
}

// The 24-bit counter wraps every 512 s; the clock keeps counting up through the wrap.
static void monotonic_across_counter_wrap() {
  FineClock c;
  uint32_t counter = 0xFFFF00;  // 256 counts before the wrap
  uint32_t previous = c.micros(counter);
  const uint32_t first = previous;
  for (int i = 0; i < 1000; i++) {
    counter = (counter + 7) & 0xFFFFFF;
    const uint32_t now = c.micros(counter);
    assert(now - previous <= 214u && now - previous >= 213u);  // 7 counts, 213.6 us
    previous = now;
  }
  // 7000 counts in all, across the wrap: 213623 us (truncated).
  assert(previous - first == 213623u);
  // A raw value with bits above 24 set (never from the hardware) is masked, not taken as a jump.
  FineClock m;
  const uint32_t a = m.micros(0x01000010);
  assert(m.micros(0x00000020) - a == 488u);  // 16 counts
}

// Steps of up to just under a whole wrap are counted in full.
static void long_step_within_one_wrap() {
  FineClock c;
  const uint32_t t0 = c.micros(5);
  const uint32_t t1 = c.micros(4);  // 2^24 - 1 counts later (511.99997 s)
  const uint32_t exact = static_cast<uint32_t>(uint64_t(0xFFFFFF) * 15625u / 512u);
  assert(t1 - t0 >= exact && t1 - t0 <= exact + 1);  // each end is truncated separately
}

// The microsecond value wraps at 2^32 (71.6 min); unsigned differences stay right across it.
static void differences_across_32_bit_microsecond_wrap() {
  FineClock c;
  uint32_t counter = 0;
  c.micros(counter);
  uint32_t before = 0;
  // Advance in steps of 2^23 counts (256 s) until the microsecond value is about to wrap.
  uint64_t total = 0;
  while (total + 0x800000 < 140737488ull - 32768) {  // 2^32 us is 140737488.355 counts
    counter = (counter + 0x800000) & 0xFFFFFF;
    total += 0x800000;
    before = c.micros(counter);
  }
  assert(before > 0xF0000000u);
  // Now cross the wrap in one-second steps and check every difference.
  uint32_t previous = before;
  bool wrapped = false;
  for (int i = 0; i < 2000; i++) {
    counter = (counter + 32768) & 0xFFFFFF;
    const uint32_t now = c.micros(counter);
    assert(now - previous == 1000000u);
    if (now < previous) wrapped = true;
    previous = now;
  }
  assert(wrapped);
}

int main() {
  rate_is_one_second_per_32768_counts();
  monotonic_across_counter_wrap();
  long_step_within_one_wrap();
  differences_across_32_bit_microsecond_wrap();
  puts("fine_clock ok");
  return 0;
}
