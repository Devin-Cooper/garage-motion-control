#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../forward_command.h"

using namespace ForwardCommand;

static void plain_forward() {
  const char *line = "p status";
  Parsed p = parse(line);
  assert(p.kind == Kind::Plain && p.command == line + 2 && p.commandLength == 6 && p.tag == nullptr);
  p = parse("p  two spaces");  // only one space is the separator; the rest is the command
  assert(p.kind == Kind::Plain && p.commandLength == 11 && p.command[0] == ' ');
}

static void tagged_forward() {
  const char *line = "p:ab12 detect gate 5 600";
  Parsed p = parse(line);
  assert(p.kind == Kind::Tagged && p.tag == line + 2 && p.tagLength == 4);
  assert(memcmp(p.tag, "ab12", 4) == 0);
  assert(p.command == line + 7 && p.commandLength == strlen("detect gate 5 600"));
  assert(strcmp(p.command, "detect gate 5 600") == 0);
  p = parse("p:Z9 x");
  assert(p.kind == Kind::Tagged && p.tagLength == 2 && p.commandLength == 1 && p.command[0] == 'x');
}

static void tag_length_limit() {
  Parsed p = parse("p:abcdefgh x");
  assert(p.kind == Kind::Tagged && p.tagLength == 8 && strcmp(p.command, "x") == 0);
  assert(parse("p:abcdefghi x").kind == Kind::BadTag);
  assert(parse("p: x").kind == Kind::BadTag);  // empty tag
}

static void bad_tag_characters() {
  assert(parse("p:ab-1 x").kind == Kind::BadTag);
  assert(parse("p:ab_1 x").kind == Kind::BadTag);
  assert(parse("p:ab\xe9 x").kind == Kind::BadTag);
  assert(parse("p:ab,1 x").kind == Kind::BadTag);
}

static void missing_space() {
  assert(parse("p:ab12").kind == Kind::BadTag);
  assert(parse("p:ab12\tx").kind == Kind::BadTag);
}

static void empty_command() {
  Parsed p = parse("p:ab ");
  assert(p.kind == Kind::Tagged && p.commandLength == 0 && *p.command == '\0');
  p = parse("p ");
  assert(p.kind == Kind::Plain && p.commandLength == 0 && *p.command == '\0');
}

static void not_forwarded() {
  assert(parse("p").kind == Kind::NotForward);
  assert(parse("status").kind == Kind::NotForward);
  assert(parse("px").kind == Kind::NotForward);
  assert(parse("").kind == Kind::NotForward);
  assert(parse(nullptr).kind == Kind::NotForward);
}

int main() {
  plain_forward();
  tagged_forward();
  tag_length_limit();
  bad_tag_characters();
  missing_space();
  empty_command();
  not_forwarded();
  printf("forward_command ok\n");
  return 0;
}
