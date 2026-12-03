#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../remote_frame.h"

static void hexOf(const uint8_t *data, size_t size, char *out) {
  for (size_t i = 0; i < size; i++) snprintf(out + 2 * i, 3, "%02X", data[i]);
}

static void expectPacket(uint8_t command, uint8_t counter, const char *hex) {
  uint8_t p[RemoteFrame::PacketBytes];
  char text[2 * RemoteFrame::PacketBytes + 1];
  RemoteFrame::packet(command, 0, counter, p);
  hexOf(p, sizeof(p), text);
  if (strcmp(text, hex) != 0) {
    printf("packet %02X %02X: got %s want %s\n", command, counter, text, hex);
    assert(false);
  }
}

static void dump() {
  static const uint8_t commands[] = {0xAA, 0xAB, 0x90, 0x95, 0xA3};
  for (size_t i = 0; i < sizeof(commands); i++) {
    uint8_t b[RemoteFrame::BodyBytes];
    char text[2 * RemoteFrame::BodyBytes + 1];
    RemoteFrame::body(commands[i], 0, 0x21, b);
    hexOf(b, sizeof(b), text);
    printf("BODY %02X 21 %s\n", commands[i], text);
  }
}

int main(int argc, char **argv) {
  if (argc > 1 && strcmp(argv[1], "dump") == 0) {
    dump();
    return 0;
  }

  const uint8_t gateway[] = {0x05, 0x70, 0x26, 0xAA, 0x01, 0xA5};
  assert(RemoteFrame::crc16Kermit(gateway, sizeof(gateway)) == 0x526F);

  expectPacket(0xAB, 0xD7, "800380030630EBABD79D711E59");
  expectPacket(0xA3, 0xFF, "800380030630EBA3FFBD710C5A");
  expectPacket(0x90, 0x0F, "800380030630EB900FBA710FF2");
  expectPacket(0xAA, 0x3A, "800380030630EBAA3AFF719EE5");
  expectPacket(0xAA, 0x61, "800380030630EBAA612671F8C7");

  uint8_t g1[RemoteFrame::PacketBytes];
  RemoteFrame::packet(0xA6, 1, 0x81, g1);
  assert(g1[5] == 0x31);
  assert(g1[9] == 0x43);

  static const char golden[] =
      "67CB9AD4AF84060E3B8B2691C5E9CC097114584E22C32B4067CB9A4E22C32B4067CB9AD4AF84060E3B8B2691C5E9CC097114584E22C32B4067CB9B4070145359B2857E24E22C32B4067CB9A4E22C32B4067CB9A91C5E9CC0971145914EB5044B627865C2C62AA61B0CC0B7B14EB5044B627865DC081D932855959CA4E22C32B4067CB9B13CC0C1297B35572070145359B2857E24C0D786D0E57100B13CC0C1297B355733063F0AA5591494832C29229F89118E29F80C5C50429DCB24C0D786D0E57100B3063F0AA559149480";
  assert(strlen(golden) == 2 * RemoteFrame::BodyBytes);
  uint8_t b[RemoteFrame::BodyBytes];
  char text[2 * RemoteFrame::BodyBytes + 1];
  RemoteFrame::body(0xAB, 0, 0x10, b);
  hexOf(b, sizeof(b), text);
  if (strcmp(text, golden) != 0) {
    printf("body got  %s\nbody want %s\n", text, golden);
    assert(false);
  }

  printf("remote_frame ok\n");
  return 0;
}
