#pragma once
// The values that tie this firmware to the light remote and the lights paired with it. They are
// published as a working example; check them against your own remote before use.
//
// The "Remote protocol and button map" section of the root README describes the packet. Capture
// your remote with the receiver sketch in tools/rf2407 and decode the capture with
// tools/remote_map.py. In a decoded 13-byte packet:
//
//   80 03 80 03 06 <group> <byte 6> <command> <counter> <checksum> <byte 10> <CRC low> <CRC high>
//
// - PacketByte6 is the byte after the group byte (30 to 33), and PacketByte10 the byte after the
//   checksum. Both stayed the same on every press of every button of the author's remote. Their
//   meaning is unknown, so they may identify the remote; with only one remote measured, that is not
//   known. These are the values most likely to differ on your remote: replace them with the ones
//   your capture shows. remote_frame.h recomputes the checks from them: the checksum is bytes 5 to
//   8 (so it includes byte 6), the CRC covers bytes 4 to 10 (so it includes both).
//   tests/remote_frame_test.cpp holds golden packets built with these values; regenerate them when
//   you change either byte.
// - Address and RadioChannel are common to this remote family as documented by the Inspire
//   Gateway project (its protocol header gives the address 4E22C32B40 and channel 7). The address is
//   also the first five bytes of the codeword for nibble 0 in remote_frame.h. tools/rf2407 is built
//   against that header and hears only this address and channel, so a capture can only confirm
//   them. A remote on another address or channel needs more than this file changed: the receiver
//   (tools/rf2407/rf2407.ino and the header it uses), the decoder (ADDRESS and the codeword table in
//   tools/remote_map.py) and the codeword table in remote_frame.h, as well as these two values.
// - RadioChannel is the nRF52840 FREQUENCY register value: 2400 + this many MHz (7, 2407 MHz).
//
// The lights accept any transmitter that sends the right bytes. There is no authentication: anyone
// nearby who sends these values can control the same lights, and the counter is not checked.

#include <stdint.h>

namespace RemoteConfig {

constexpr uint8_t PacketByte6 = 0xEB;
constexpr uint8_t PacketByte10 = 0x71;
constexpr uint8_t Address[5] = {0x4E, 0x22, 0xC3, 0x2B, 0x40};
constexpr uint8_t RadioChannel = 7;

}  // namespace RemoteConfig
