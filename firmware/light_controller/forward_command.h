#pragma once
// The `p` prefix of a console line on the secondary. Pure: no Arduino dependency.
//
//   p <command>          forwarded, untagged (as typed by a person)
//   p:<tag> <command>    forwarded with a tag of 1 to 8 characters from [0-9A-Za-z], so a host
//                        can tie the R,<n>,sent,<tag> or R,0,refused,<tag>,... line to what it sent
// The tag is never sent over the radio; only <command>, the text after the single space, is.

#include <stddef.h>
#include <string.h>

namespace ForwardCommand {

constexpr size_t MaxTag = 8;

enum class Kind { NotForward, Plain, Tagged, BadTag };

struct Parsed {
  Kind kind;
  const char *tag;       // Tagged only, not NUL-terminated
  size_t tagLength;
  const char *command;   // Plain and Tagged: the text after the single space (may be empty)
  size_t commandLength;
};

inline bool tagChar(char c) {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

inline Parsed parse(const char *line) {
  Parsed p = {Kind::NotForward, nullptr, 0, nullptr, 0};
  if (line == nullptr || line[0] != 'p') return p;
  if (line[1] == ' ') {
    p.kind = Kind::Plain;
    p.command = line + 2;
    p.commandLength = strlen(p.command);
    return p;
  }
  if (line[1] != ':') return p;  // includes a bare `p`, which is a local command
  size_t n = 0;
  while (tagChar(line[2 + n])) n++;
  if (n == 0 || n > MaxTag || line[2 + n] != ' ') {
    p.kind = Kind::BadTag;
    return p;
  }
  p.kind = Kind::Tagged;
  p.tag = line + 2;
  p.tagLength = n;
  p.command = line + 3 + n;
  p.commandLength = strlen(p.command);
  return p;
}

}  // namespace ForwardCommand
