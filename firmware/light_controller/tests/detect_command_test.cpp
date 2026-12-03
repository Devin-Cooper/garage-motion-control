#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../detect_command.h"

static void accepts_exact_forms() {
  bool on = false;
  assert(parseRemote("remote on", on) && on);
  assert(parseRemote("remote off", on) && !on);
}

static void rejects_everything_else() {
  bool on = true;
  assert(!parseRemote("remote", on));
  assert(!parseRemote("remote ", on));
  assert(!parseRemote("remote maybe", on));
  assert(!parseRemote("remote on ", on));
  assert(!parseRemote("remote onx", on));
  assert(!parseRemote("remote off now", on));
  assert(!parseRemote("Remote on", on));
  assert(!parseRemote("", on));
  assert(!parseRemote(nullptr, on));
  assert(on);  // a rejected line leaves the output alone
}

static DetectAction parsed(const char *text) {
  DetectAction a = {DetectOp::Show, 0xFFFF, 0xFFFF};
  assert(parseDetect(text, a));
  return a;
}

static void detect_accepts_each_command() {
  assert(parsed("show").op == DetectOp::Show);
  assert(parsed("save").op == DetectOp::Save);
  assert(parsed("defaults").op == DetectOp::Defaults);
  DetectAction a = parsed("gate 3 1500");
  assert(a.op == DetectOp::Gate && a.a == 3 && a.b == 1500);
  a = parsed("gate 15 65535");
  assert(a.a == 15 && a.b == 65535);
  a = parsed("gate 0 1");
  assert(a.a == 0 && a.b == 1);
  a = parsed("range 2 9");
  assert(a.op == DetectOp::Range && a.a == 2 && a.b == 9);
  a = parsed("range 4 4");
  assert(a.a == 4 && a.b == 4);
  a = parsed("range 0 15");
  assert(a.a == 0 && a.b == 15);
}

static void detect_rejects_bad_input() {
  const char *bad[] = {"gate 16 100", "gate 3 0", "gate 3 65536", "gate 3 65537", "gate 3 70000", "gate 3 99999999999", "range 5 4",
                       "range 0 16", "range 16 16", "gate 3", "gate", "gate ", "gate 3 ", "gate  3 100",
                       "gate 3  100", "gate 3 100 ", "gate 3 100 4", "gate -1 100", "gate 3 -5", "gate +3 100",
                       "gate 0x3 100", "gate 3 10x", "gate 3 1.5", "range 3", "range 3 4 5", "range 3 4 ",
                       "show now", "show ", "save now", "defaults x", "Show", "", "bogus", "gate a b"};
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    DetectAction a = {DetectOp::Save, 7, 9};
    assert(!parseDetect(bad[i], a));
    assert(a.op == DetectOp::Save && a.a == 7 && a.b == 9);  // a refused line leaves the output alone
  }
  DetectAction a;
  assert(!parseDetect(nullptr, a));
}

static void apply_changes_settings() {
  DetectorSettings s = DetectorSettings::defaults();
  DetectAction a = {DetectOp::Gate, 5, 1234};
  assert(applyDetect(a, s) && s.trigger[5] == 1234 && s.trigger[4] == DetectorConfig::Trigger[4]);
  a = {DetectOp::Range, 3, 8};
  assert(applyDetect(a, s) && s.firstGate == 3 && s.lastGate == 8);
  a = {DetectOp::Defaults, 0, 0};
  assert(applyDetect(a, s));
  const DetectorSettings d = DetectorSettings::defaults();
  assert(!memcmp(&s, &d, sizeof(s)));
}

static void apply_refuses_what_it_does_not_handle() {
  DetectorSettings s = DetectorSettings::defaults();
  const DetectorSettings before = s;
  DetectAction show = {DetectOp::Show, 0, 0}, save = {DetectOp::Save, 0, 0};
  assert(!applyDetect(show, s) && !applyDetect(save, s));
  DetectAction badGate = {DetectOp::Gate, 16, 100}, zero = {DetectOp::Gate, 3, 0};
  DetectAction backwards = {DetectOp::Range, 5, 4}, tooHigh = {DetectOp::Range, 0, 16};
  assert(!applyDetect(badGate, s) && !applyDetect(zero, s));
  assert(!applyDetect(backwards, s) && !applyDetect(tooHigh, s));
  assert(!memcmp(&s, &before, sizeof(s)));
}

// Leading zeros are digits like any other: the value is what counts, however many there are.
static void detect_accepts_leading_zeros() {
  DetectAction a = parsed("gate 03 0100");
  assert(a.op == DetectOp::Gate && a.a == 3 && a.b == 100);
  a = parsed("range 00 015");
  assert(a.op == DetectOp::Range && a.a == 0 && a.b == 15);
  char line[200] = "gate 0000000000000000000000000000000000000000000000000015 ";
  strcat(line, "00000000000000000000000000000000000000000000000000000000000000000000065535");
  a = parsed(line);
  assert(a.op == DetectOp::Gate && a.a == 15 && a.b == 65535);
  DetectAction keep = {DetectOp::Save, 7, 9};
  assert(!parseDetect("gate 3,100", keep) && !parseDetect("range 1-5", keep) && !parseDetect("gate 3\t100", keep));
  assert(!parseDetect("gate 0016 100", keep) && !parseDetect("gate 3 0000065536", keep));
  assert(keep.op == DetectOp::Save && keep.a == 7 && keep.b == 9);
}

int main() {
  accepts_exact_forms();
  rejects_everything_else();
  detect_accepts_each_command();
  detect_rejects_bad_input();
  detect_accepts_leading_zeros();
  apply_changes_settings();
  apply_refuses_what_it_does_not_handle();
  printf("detect_command ok\n");
  return 0;
}
