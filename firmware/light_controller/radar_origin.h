#pragma once
// Who asked the radar service for the request now in progress, so its one result goes back to
// the right place. Pure: no hardware, no clock.
//
// A link request carries the ReplyStore ticket of the command that made it. Its result goes into
// a link reply only while that same ticket is still the stored command and its reply is still
// running; a result for a command that has since been replaced, timed out or cleared is dropped,
// so it can never land in a newer command's reply. The result of the board's own automatic
// energy-mode request is printed on USB only when it is an error (a useful wiring diagnostic).

#include <stdint.h>

enum class RadarOrigin : uint8_t { None, Usb, Link, Auto };

class RadarRouter {
 public:
  enum class Route { Usb, LinkReply, Discard };

  // A request was accepted by the radar service. ticket matters only for Link.
  void sent(RadarOrigin origin, uint32_t ticket) {
    origin_ = origin;
    ticket_ = origin == RadarOrigin::Link ? ticket : 0;
  }

  // Call once per result; clears the origin. currentTicket and replyRunning describe the link
  // command stored now; isError says the result text starts with `error`.
  Route result(uint32_t currentTicket, bool replyRunning, bool isError) {
    const RadarOrigin origin = origin_;
    const uint32_t ticket = ticket_;
    origin_ = RadarOrigin::None;
    ticket_ = 0;
    switch (origin) {
      case RadarOrigin::Usb: return Route::Usb;
      case RadarOrigin::Link:
        return ticket != 0 && ticket == currentTicket && replyRunning ? Route::LinkReply : Route::Discard;
      case RadarOrigin::Auto: return isError ? Route::Usb : Route::Discard;
      case RadarOrigin::None: return Route::Discard;
    }
    return Route::Discard;
  }

  // True while a request made by the link command with this ticket waits for its result.
  bool pendingForLink(uint32_t ticket) const {
    return origin_ == RadarOrigin::Link && ticket != 0 && ticket_ == ticket;
  }

 private:
  RadarOrigin origin_ = RadarOrigin::None;
  uint32_t ticket_ = 0;
};
