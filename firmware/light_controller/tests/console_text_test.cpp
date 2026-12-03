#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../console_text.h"

// An unrecognised command must read as a failure: its reply starts with `error`, and still lists
// the commands.
static void unknown_command_replies_are_errors() {
  assert(ConsoleText::isError(ConsoleText::PrimaryUnknown));
  assert(ConsoleText::isError(ConsoleText::SecondaryUnknown));
  assert(strncmp(ConsoleText::PrimaryUnknown, "error unknown command; ", 23) == 0);
  assert(strncmp(ConsoleText::SecondaryUnknown, "error unknown command; ", 23) == 0);
  assert(strstr(ConsoleText::PrimaryUnknown, "commands: status cancel off resume radar detect remote 0..9"));
  assert(strstr(ConsoleText::SecondaryUnknown, "commands: status radar detect p <primary command>"));
}

// A console line too long for the buffer is a failure too.
static void overflow_reply_is_an_error() {
  assert(ConsoleText::isError(ConsoleText::CommandTooLong));
  assert(strcmp(ConsoleText::CommandTooLong, "error command too long") == 0);
}

static void error_prefix_rule() {
  assert(ConsoleText::isError("error radar busy"));
  assert(ConsoleText::isError("error"));
  assert(!ConsoleText::isError("radar command accepted"));
  assert(!ConsoleText::isError(" error"));
  assert(!ConsoleText::isError("Error"));
  assert(!ConsoleText::isError("erro"));
  assert(!ConsoleText::isError(""));
  assert(!ConsoleText::isError(nullptr));
}

int main() {
  unknown_command_replies_are_errors();
  overflow_reply_is_an_error();
  error_prefix_rule();
  puts("console_text ok");
  return 0;
}
