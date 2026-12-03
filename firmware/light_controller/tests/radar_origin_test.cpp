#include <assert.h>
#include <stdio.h>

#include "../radar_origin.h"

typedef RadarRouter::Route Route;

static void usb_result_goes_to_usb() {
  RadarRouter r;
  r.sent(RadarOrigin::Usb, 0);
  assert(!r.pendingForLink(0));
  assert(r.result(7, true, false) == Route::Usb);  // a running link command does not capture it
  assert(r.result(7, true, false) == Route::Discard);  // the origin was cleared by the first result
}

static void link_result_goes_to_its_reply() {
  RadarRouter r;
  r.sent(RadarOrigin::Link, 5);
  assert(r.pendingForLink(5));
  assert(!r.pendingForLink(6));
  assert(r.result(5, true, false) == Route::LinkReply);
  assert(!r.pendingForLink(5));
  // The same ticket but the reply no longer running (finished, rejected or cleared): dropped.
  r.sent(RadarOrigin::Link, 5);
  assert(r.result(5, false, false) == Route::Discard);
}

static void late_radar_result_discarded() {
  RadarRouter r;
  r.sent(RadarOrigin::Link, 5);
  assert(r.result(6, true, false) == Route::Discard);
  assert(!r.pendingForLink(5));
  r.sent(RadarOrigin::Link, 5);
  assert(r.result(0, false, false) == Route::Discard);  // the store was cleared by a new secondary session
}

static void auto_result_discarded() {
  RadarRouter r;
  r.sent(RadarOrigin::Auto, 0);
  assert(!r.pendingForLink(0));
  assert(r.result(0, false, false) == Route::Discard);
  r.sent(RadarOrigin::Auto, 3);
  assert(!r.pendingForLink(3));
  assert(r.result(3, true, false) == Route::Discard);
  RadarRouter none;
  assert(none.result(0, false, false) == Route::Discard);  // a result nobody asked for
  assert(none.result(0, false, true) == Route::Discard);   // even an error
}

// An automatic energy-mode request whose result is an error goes to USB, never into a reply.
static void auto_error_result_goes_to_usb() {
  RadarRouter r;
  r.sent(RadarOrigin::Auto, 0);
  assert(r.result(5, true, true) == Route::Usb);
  assert(r.result(5, true, true) == Route::Discard);  // cleared
  // Link and USB results are routed as before whether or not they are errors.
  r.sent(RadarOrigin::Link, 5);
  assert(r.result(5, true, true) == Route::LinkReply);
  r.sent(RadarOrigin::Link, 5);
  assert(r.result(6, true, true) == Route::Discard);
  r.sent(RadarOrigin::Usb, 0);
  assert(r.result(0, false, true) == Route::Usb);
}

// Ticket 0 names no command, even if the caller says a reply is running.
static void ticket_zero_never_routed_to_a_reply() {
  RadarRouter r;
  r.sent(RadarOrigin::Link, 0);
  assert(!r.pendingForLink(0));
  assert(r.result(0, true, false) == Route::Discard);
  r.sent(RadarOrigin::Link, 4);
  assert(r.result(4, true, false) == Route::LinkReply);
}

int main() {
  usb_result_goes_to_usb();
  link_result_goes_to_its_reply();
  late_radar_result_discarded();
  auto_result_discarded();
  auto_error_result_goes_to_usb();
  ticket_zero_never_routed_to_a_reply();
  puts("radar_origin ok");
  return 0;
}
