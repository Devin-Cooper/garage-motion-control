#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../answer_hold.h"

typedef AnswerHold::Action Action;

static void waits_then_sends() {
  AnswerHold h;
  const uint8_t a[3] = {1, 2, 3};
  assert(!h.holding());
  h.hold(a, 3, 5000);
  assert(h.holding() && h.length() == 3 && !memcmp(h.data(), a, 3));
  assert(h.due(5000) == Action::Wait);
  assert(h.due(5000 + 1499) == Action::Wait);
  assert(h.due(5000 + 1500) == Action::Send);
}

static void drops_at_deadline() {
  AnswerHold h;
  const uint8_t a[1] = {9};
  h.hold(a, 1, 100);
  assert(h.due(100 + 9999) == Action::Send);
  assert(h.due(100 + 10000) == Action::Drop);
  assert(h.due(100 + 50000) == Action::Drop);
}

static void clear_empties() {
  AnswerHold h;
  const uint8_t a[2] = {1, 2};
  h.hold(a, 2, 0);
  h.clear();
  assert(!h.holding() && h.length() == 0);
}

static void hold_replaces() {
  AnswerHold h;
  const uint8_t a[2] = {1, 2}, b[4] = {7, 8, 9, 10};
  h.hold(a, 2, 0);
  h.hold(b, 4, 3000);
  assert(h.length() == 4 && !memcmp(h.data(), b, 4));
  assert(h.due(3000 + 1499) == Action::Wait);
  assert(h.due(3000 + 1500) == Action::Send);
}

static void across_micros_rollover() {
  AnswerHold h;
  const uint8_t a[1] = {5};
  h.hold(a, 1, 0xFFFFFF00u);
  assert(h.due(0xFFFFFF00u + 1499) == Action::Wait);
  assert(h.due(0xFFFFFF00u + 1500) == Action::Send);  // wraps past zero
  assert(h.due(0xFFFFFF00u + 9999) == Action::Send);
  assert(h.due(0xFFFFFF00u + 10000) == Action::Drop);
}

// A poll taken so late before the rollover that its deadline wraps past zero while the clock has not.
static void deadline_wraps_before_the_clock() {
  AnswerHold h;
  const uint8_t a[1] = {5};
  h.hold(a, 1, 0xFFFFF000u);
  assert(h.due(0xFFFFF000u + 100) == Action::Wait);
  assert(h.due(0xFFFFF000u + 1500) == Action::Send);
  assert(h.due(0xFFFFF000u + 9999) == Action::Send);
  assert(h.due(0xFFFFF000u + 10000) == Action::Drop);
}

int main() {
  waits_then_sends();
  drops_at_deadline();
  clear_empties();
  hold_replaces();
  across_micros_rollover();
  deadline_wraps_before_the_clock();
  printf("answer_hold ok\n");
  return 0;
}
