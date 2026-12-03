#pragma once
// Console reply texts both roles share, and the rule for spotting a failure. Pure.
//
// Every reply that reports a failure starts with `error`, so a program reading the console (the Mac
// tool's `send`) can tell success from failure by the first word alone. That includes a command
// the board does not recognise.

#include <string.h>

namespace ConsoleText {

// The reply to a line the primary does not recognise, over USB and over the link alike.
constexpr const char *PrimaryUnknown = "error unknown command; commands: status cancel off resume radar detect remote 0..9";
// The reply to a console line longer than the line buffer, on both roles (the line is discarded).
constexpr const char *CommandTooLong = "error command too long";
// The reply to a line the secondary does not recognise (typed at its own console, not forwarded).
constexpr const char *SecondaryUnknown = "error unknown command; commands: status radar detect p <primary command>";

// True for a reply or result text that reports a failure.
inline bool isError(const char *text) { return text != nullptr && strncmp(text, "error", 5) == 0; }

}  // namespace ConsoleText
