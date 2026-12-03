# Uno relay bench

This bench sketch controls seven active-high relay drivers on D2 through D8 of an Arduino Uno whose relay contacts are wired across the handheld remote's buttons. It sets all outputs LOW at startup and accepts presses over USB serial, so a capture run can press each button for a known time. Keep the lights unpowered, or well away, during a run. If the Uno already runs a program you want to keep, back it up first as described below. Opening the Uno serial port can reset the board. Both sketches in `References/garage_remote/` press buttons during startup.

From the repository root, compile with the Arduino AVR Boards core using `arduino-cli compile --fqbn arduino:avr:uno firmware/relay_bench`.

### Backing up an existing program

For an identified classic Uno with an ATmega328P and the stock serial bootloader, the following read-only example uses AVRDUDE 8.x (`-A` preserves trailing erased bytes). The Arduino IDE 1.8 bundled AVRDUDE 6.3 lacks this option. Set `UNO_PORT` to the relay box's port. Work in a new private backup directory. Opening USB serial can restart the existing application between reads.

```sh
avrdude -p atmega328p -c arduino -P "$UNO_PORT" -b 115200 -n -A -U flash:r:original-1.bin:r
avrdude -p atmega328p -c arduino -P "$UNO_PORT" -b 115200 -n -A -U flash:r:original-2.bin:r
cmp original-1.bin original-2.bin && shasum -a 256 original-1.bin original-2.bin
wc -c original-*.bin
```

Check the target identity, expected full flash size (32,768 bytes on the ATmega328P), meaningful application bytes and confirmed boot boundary. An identical pair of empty or protected reads is insufficient. Keep the original dumps, hashes and tool settings in two locations. For the stock 32,256-byte application region, extract exactly that many bytes from the verified full image. If the bootloader cannot provide a full read, an ISP programmer is needed; that is not covered here.

After the backup passes (or if there is nothing to keep), use `arduino-cli upload --fqbn arduino:avr:uno --port "$UNO_PORT" firmware/relay_bench` with the compiled sketch. Verify `HELLO` and `STATUS` before connecting the remote battery. After the bench work, use the verified application-only image for restoration and compare an independent read of the whole application range with the saved bytes.

## Serial protocol

Use 115200 baud, 8N1. Commands are case-sensitive ASCII lines ending in LF or CRLF. Allow up to two seconds for the Uno to reset when opening its USB port, then send `HELLO`. Each event contains its own device timestamp where shown. Timestamps are unsigned milliseconds since reset, wrapping at 2³². An assertion or release reports the electrical drive change on the Uno pins. Mechanical contact timing and RF activity require separate observations.

| Send | Receive |
| --- | --- |
| `HELLO` | `READY relay_bench 1` |
| `STATUS` | `IDLE <ms>` or `BUSY <id> <ms>` |
| `PRESS <id> <button> <duration_ms>` | `ASSERT <id> <ms>`, then `RELEASE <id> <ms> timer` |
| `STOP` | `RELEASE <active_id> <ms> stop` if active, otherwise `IDLE <ms>` |

Assign a unique ID for each attempt using 1–40 ASCII letters, digits, hyphens or underscores. Send durations as decimal integers from 1 to 15000 ms. The Uno accepts one press at a time. Wait for release and allow at least 50 ms for contacts to settle before the next press. During that interval a new press returns `ERR settling`. `STOP` releases whichever press is active. The local timer releases the relays even if the serial client disappears while the Uno remains powered. Power loss or reset can interrupt an event before its release is logged.

Each line may contain up to 95 bytes before LF, including an optional CR. An oversized line is discarded through its newline. Commands return `ERR` followed by one reason token: `line`, `command`, `busy`, `settling`, `id`, `button`, or `duration`. An error leaves any active press on its original timer. If a release acknowledgement goes missing, stop the run and check the relay state before retrying.

## Relay map

These pairs come from the [original relay sketch](../../References/garage_remote/garage_remote.ino) and match one particular relay box. Confirm them against your own wiring. To reproduce the reference's Confirm and Group A holds, send `confirm` for 5000 ms or `group_a` for 15000 ms.

| Button token | Pins | Button token | Pins |
| --- | --- | --- | --- |
| `on` | D4, D5 | `off` | D4, D6 |
| `confirm` | D7, D3 | `nightlight` | D6, D8 |
| `brightness_up` | D4, D3 | `brightness_down` | D3, D8 |
| `temp_up` | D7, D6 | `temp_down` | D7, D5 |
| `cycle` | D8, D5 | `group_a` | D2, D3 |
| `group_b` | D2, D5 | `group_c` | D2, D6 |

For example, send `PRESS pilot-01 cycle 300`. Record both `ASSERT pilot-01 <ms>` and `RELEASE pilot-01 <ms> timer` with host receipt times. After the run, if you backed up an earlier program, restore it and verify the full application readback before putting the box back into service.
