# Garage motion lighting

Presence-controlled garage lighting: a 24 GHz radar decides whether anyone is in the garage, and the controller turns the lights on, dims them and turns them off by radio. It does not drive a relay or touch the lights' wiring. Instead it replaces the lights' handheld 2.4 GHz remote, transmitting the remote's own packets from an nRF52840 board. An optional second radar board covers a blind spot over a private radio link, and doubles as a wireless console and data logger for both boards.

## Status

Read this before building anything.

- **The single-board controller has run on a bench.** It read its radar in energy mode, ran its state machine and console, and sent its boot Off and a presence On with no radio faults. The packet format was proven against a real light by the [transmit test](#transmit-test), which also lists what was not tested. The JP button, the bypass switch and range at the installed distance have not been exercised yet.
- **The two-board link, the remote console, saved settings and the logging tool build and pass their automated tests, but have not yet been run on hardware.** Adding the link also rewrote the light transmit driver, so even a single primary board running the current firmware is untested on hardware. A [first power-up checklist](firmware/light_controller/README.md#first-power-up-checklist) is provided for exactly this reason.
- **One open report is unverified:** after the lights dim and are restored, the next timeout may turn them off instead of dimming again.

## What you need

| Part | Used here | Notes |
| --- | --- | --- |
| Controller board | ProMicro-style nRF52840 board (marked V1940), with the nice!nano build of the Adafruit nRF52 bootloader | One for the controller, a second for the optional second radar |
| Radar | Hi-Link HLK-LD2420 24 GHz presence module, firmware v1.6.1 | One per board |
| JP button | Momentary, normally open | Primary only |
| Bypass switch | Toggle (maintained contact) | Primary only |
| Status pixel | One WS2812-type pixel | Optional, primary only; read the caution in the [wiring section](firmware/light_controller/README.md#wiring) |
| Radar range tester | LilyGO TTGO T-Display (ESP32) | Optional, for trying a radar position before installing |
| Capture bench | A second nRF52840 board, and an Arduino Uno with relays wired across the remote's buttons | Only for capturing your own remote; see [Adapting it to your own lights](#adapting-it-to-your-own-lights) |

**Lights.** The lights must be driven by the same family of 2.4 GHz remote: Nordic-style 1 Mbit/s packets on 2407 MHz in the 13-byte layout described under [Remote protocol and button map](#remote-protocol-and-button-map). The Inspire Gateway project documents another remote of this family (see [Acknowledgements](#acknowledgements)). The reliable way to tell is to capture your remote with the receiver sketch in `tools/rf2407` and see whether `tools/remote_map.py` decodes it.

## How it behaves

- Presence turns the lights on.
- With nobody seen for 60 s the lights dim to the nightlight; after 120 s they turn off. Presence while dimmed brings them back up.
- The **JP button** sets a warm nightlight (Nightlight, then Temperature Down held for 5 s) that stays until the off timeout.
- The **bypass switch**, when open, extends the timeouts to 50 minutes (dim) and 60 minutes (off). Closing it again while the lights are on turns them off and ignores presence for about 5 s.
- With the second board, presence seen by either radar counts.

The [controller manual](firmware/light_controller/README.md#operation) has the full state table, timeouts and edge cases.

## Repository layout

| Path | Holds |
| --- | --- |
| [`firmware/light_controller/`](firmware/light_controller/README.md) | The controller sketch, built as `primary` (the light controller) or `secondary` (the second radar), its native tests and its manual |
| [`firmware/relay_bench/`](firmware/relay_bench/README.md) | Uno sketch that presses the handheld remote's buttons through relays, for capturing a remote |
| [`tools/rf2407/`](tools/rf2407/README.md) | nRF52840 receive-only sketch that captures the remote's 2407 MHz packets |
| `tools/remote_trial.py`, `tools/remote_matrix.py`, `tools/remote_map.py` | Run capture trials on the bench and decode them into a button map |
| `tools/garage_link.py` | Records the two-board link's log, sends console commands and summarises the log |
| `tools/garage.py` | Relay and command tool for the ESP32 radar range tester |
| `tools/tests/` | Tests for `garage_link.py` |
| `captures/` | Decoded summaries of the two capture sessions behind the protocol description (`map.md`, `map.json`, `manifest.jsonl`); the raw per-trial captures are not included |
| `src/`, `platformio.ini`, `flash-local.sh` | The ESP32 radar range tester. `src/radar.cpp` and the radar command files are also compiled into the controller. |
| `References/garage_remote/` | The original Uno sketch that pressed the remote's buttons through relays, whose behaviour the controller reproduces |

## Getting started

### Build prerequisites

- Arduino CLI is the build tool for the nRF52840 sketches. Add Adafruit's board-manager index as the Adafruit nRF52 core's installation instructions describe, then install the core at version 1.7.0 and the NeoPixel library:

  ```sh
  arduino-cli core install adafruit:nrf52@1.7.0
  arduino-cli lib install "Adafruit NeoPixel"
  ```

- On Apple silicon, the core's compilers are Intel binaries and need Rosetta (`softwareupdate --install-rosetta`).
- Python 3 for the tools, with `pyserial` in a project environment (below).
- PlatformIO only if you build the ESP32 radar range tester.

The tools and the commands in this README were written on macOS (serial ports appear as `/dev/cu.usbmodem*`, and the upload tool is found under `~/Library/Arduino15`). Adjust the paths on other systems.

### A single-board controller

1. Wire the board, radar, JP button and bypass switch as in the manual's [wiring section](firmware/light_controller/README.md#wiring). Without a switch, a jumper from pad 024 to GND selects normal timeouts.
2. Build the primary image: `sh firmware/light_controller/build.sh primary`.
3. Flash `build/primary/garage-primary.zip` as in [Building and flashing](firmware/light_controller/README.md#flash).
4. Open the board's USB console at 115200 baud and send `status`. The first line must be `role=primary`, and after a few seconds `radar=live energy_mode=1`.
5. Send `radar read` and keep its output: it is the radar module's original configuration.
6. Work through stage 1, step 2 of the [first power-up checklist](firmware/light_controller/README.md#first-power-up-checklist) with the lights in view.
7. Record the empty garage's radar energies (`clear_peak_g0_to_g15` in `status`) and set the [detector triggers](firmware/light_controller/README.md#detector-triggers) from them. The compiled-in triggers are placeholders.

### Adding the second board

1. Wire its radar exactly like the primary's; nothing else is connected.
2. Build and flash the secondary image (`sh firmware/light_controller/build.sh secondary`, then `build/secondary/garage-secondary.zip`). Never flash the primary image to this board: it would transmit to the lights at power-up.
3. Check its console says `role=secondary`, then `link=up` once the primary is running.
4. Follow the rest of stage 1 and stage 2 of the [first power-up checklist](firmware/light_controller/README.md#first-power-up-checklist), and the advice on [placing two radars in one room](firmware/light_controller/README.md#placing-two-radars-in-one-room).

### Logging on the computer

1. Create the project environment once, from the repository root:

   ```sh
   python3 -m venv .venv
   .venv/bin/pip install pyserial
   ```

2. Plug in the secondary and start the logger: `caffeinate -i .venv/bin/python tools/garage_link.py log`.
3. From another terminal, send commands with `.venv/bin/python tools/garage_link.py send "p status"` and read the log with `.venv/bin/python tools/garage_link.py summary --hours 1`.
4. Follow stage 3 of the [first power-up checklist](firmware/light_controller/README.md#first-power-up-checklist). The [link logging tool](#the-link-logging-tool) section describes the tool in full.

## Adapting it to your own lights

The firmware is set up for the author's own remote and lights, and their values are published as a working example in one file, [`firmware/light_controller/remote_config.h`](firmware/light_controller/remote_config.h):

- **Packet bytes 6 and 10** (`EB` and `71` here) were fixed on every press of the author's remote. Their meaning is unknown, so they may identify the remote. These are the values most likely to differ on yours.
- **The radio address and channel** (`4E22C32B40`, 2407 MHz) are common to this remote family as documented by the Inspire Gateway project. The capture receiver is built against Inspire Gateway's header and hears only that address and channel, so a capture can confirm these two values but cannot find different ones.

To control your own lights:

1. Build the [capture bench](#capturing-a-remote): an nRF52840 running `tools/rf2407` and the Uno relay bench pressing the remote's buttons.
2. Capture each button and decode the session with `tools/remote_map.py`. If your remote is of the same family, the packets decode with every checksum and CRC correct.
3. Read bytes 6 and 10 from the decoded packets, as the comment in `remote_config.h` explains, replace them, regenerate the golden packets in `tests/remote_frame_test.cpp` (below), and rebuild.

If the receiver hears nothing from your remote, it may use another address or channel. That needs more than `remote_config.h` changed: the receiver (`tools/rf2407/rf2407.ino` and the header it is built against), the decoder (`tools/remote_map.py`) and the codeword table in `remote_frame.h` as well.

The [protocol section](#remote-protocol-and-button-map) below tells you which bytes are fixed, which is the counter, how the checksum and CRC are computed, and which command byte each button sends. The controller uses only group `30` (all groups) and the On, Off, Confirm, Nightlight, brightness, temperature and Cycle commands.

Other places that depend on the remote, and do not change with `remote_config.h`:

- `firmware/light_controller/remote_frame.h`: the 16-entry codeword table, which encodes the address.
- `firmware/light_controller/tests/remote_frame_test.cpp`: golden packets and frame bodies built with the current bytes 6 and 10. Regenerate them when you change either byte, or the native tests fail.
- `tools/remote_map.py`: the address and the codeword table, for decoding.
- `tools/rf2407/rf2407.ino`: takes its radio channel and address from the Inspire Gateway protocol header it is built against, and checks the channel is 7.

`src/` (the ESP32 tester) has nothing to do with the remote.

## Remote protocol and button map

Measured on December 2, 2026 over 331 relay presses (330 in the two decoded sessions). Every decoded packet passed the checksum, and all 99 packets whose last byte was recovered passed the CRC. Short taps give about 24 frames, which was too few to recover the final CRC byte in 33 trials; their first CRC byte matched. The per-trial tables are in [`captures/2026-12-02-wide/map.md`](captures/2026-12-02-wide/map.md) (the whole packet) and [`captures/2026-12-02/map.md`](captures/2026-12-02/map.md) (an earlier 188-byte receive window that cut off the last byte).

The remote transmits at 2407 MHz, 1 Mbit/s GFSK, as a stream of 64-bit codewords. Each codeword carries one nibble, low nibble first, and the codeword for 0 begins with the receiver address `4E22C32B40`. The table of 16 codewords is in [tools/remote_map.py](tools/remote_map.py). One packet is 13 bytes, repeated every 3.906 ms while the button is active:

| Bytes | Value | Meaning |
| --- | --- | --- |
| 0–3 | `80 03 80 03` | Fixed start |
| 4 | `06` | Length of bytes 5–10 |
| 5 | `30`–`33` | `30` plus group: 0 all, 1 A, 2 B, 3 C |
| 6 | `EB` | Fixed on this remote. Its meaning is unknown; it may identify the remote. |
| 7 | command | See below |
| 8 | counter | Goes up by one on every press of any button and wraps at 256 |
| 9 | checksum | Bytes 5 + 6 + 7 + 8, modulo 256 |
| 10 | `71` | Fixed on this remote |
| 11–12 | CRC | CRC-16/KERMIT (polynomial 0x1021, reflected form 0x8408, initial value 0, no final XOR) over bytes 4–10, low byte first |

| Button (relay token) | Tap | Hold | Behaviour |
| --- | --- | --- | --- |
| On (`on`) | `AA` | `AC` | A tap sends about 24 frames after release. A hold starts sending `AC` about 1.4 s after the press and continues until release. |
| Off (`off`) | `AB` | `AB` | Starts about 130 ms after the press and repeats until release |
| Confirm (`confirm`) | `95` | `B5` | Tap and hold timing as for On |
| Brightness up, down | `A6`, `A7` | same | Repeats until release |
| Temperature up, down (`temp_up`, `temp_down`) | `A4`, `A3` | same | Repeats until release |
| Cycle (`cycle`) | `92`, `93`, `94` | same | Steps through the three values on successive presses |
| Nightlight (`nightlight`) | `90` | same | Repeats until release |
| Group A, B, C | `A1`, `A0` | `A8` | Taps alternate `A1` and `A0`. Tap and hold timing as for On. Byte 5 names the group. |

The packet stays the same for the whole of a press. On and Off always carried group byte `30`. Brightness, temperature and Confirm carried the selected group when they directly followed a group press, and `30` after an On or Off press.

The 5-second Confirm hold and the 15-second group and Power holds were each recorded in three runs. They send `B5`, `A8` and `AC` for the full hold. The fixed bytes, the counter sequence and the checks were unchanged afterwards, so the remote showed no generated key or rolling code: every byte is either fixed, the counter, or computed from the others. The transmit test below shows the lights do not check the counter.

The remote that [Inspire Gateway](https://github.com/PricelessToolkit/Inspire_Gateway) documents as `2ANO4-25W2R4G` uses this same encoding. Its stored 188-byte frames decode to `80 03 80 03 05 70 26 <command> 01 A5 <CRC>` with the same command bytes for on, off, brightness and temperature, and the CRC above reproduces its check bytes. That project replays whole captured frames and reports that the light needs a wake leader of about 87 bits before the frame and about 150 repeats.

## Transmit test

On December 2, 2026 a bench nRF52840 sent packets built from the layout above to one powered light at bench distance, with a person watching. The frame builder needs one rule beyond the codeword table: the last bit of each codeword is 1 when the next nibble is 1, 7, A, B or C, and 0 otherwise. Four extra bits `0100` follow the eighth codeword, whose last bit is 1. The controller's frame builder, [`remote_frame.h`](firmware/light_controller/remote_frame.h), follows the same rules.

| Tested | Result |
| --- | --- |
| Off and On, wake leader on every frame, 150 repeats | Both worked |
| Off with no wake leader, and with a leader before the first frame only | Both worked |
| Off with 20 repeats and with 5 repeats | Both worked |
| Off with the same counter as the previous command, a much lower counter, and a counter far ahead | All worked, and a lower counter afterwards still worked |
| Nightlight, Confirm, Nightlight then a 5 s Temperature Down hold, Confirm then Off, On | Each did what the handheld remote does. On afterwards returned full brightness and normal colour. |

All packets used group byte `30`. Range at the installed distance and the minimum reliable repeat count there are untested. The test sketch was throwaway and is not in the repository.

## Capturing a remote

The capture bench has two USB devices: an Arduino Uno that presses the remote's buttons through relays, and an nRF52840 that listens at 2407 MHz.

```mermaid
flowchart LR
    Host["Computer"] -->|"USB serial 115200"| Uno["Uno relay bench"]
    Uno -->|"D2 through D8, active HIGH"| Box["Relay drivers and contacts"]
    Box -->|"Button contact pairs"| Remote["Handheld remote"]
    Remote -. "2407 MHz" .-> RX["nRF52840 receiver"]
    RX -->|"USB serial 921600"| Host
```

- **Receiver.** [`tools/rf2407`](tools/rf2407/README.md) is a receive-only sketch that reports signal strength and, in capture mode, every packet buffer that matches the address. It is built against the Inspire Gateway protocol header (below).
- **Relay bench.** [`firmware/relay_bench`](firmware/relay_bench/README.md) presses one button pair for a set time on command. If the Uno already runs a program you want to keep, back it up first as that README describes.
- Keep the remote and relay box away from the lights while capturing, or keep the lights unpowered.

### Building the receiver

Install Arduino CLI and the Adafruit nRF52 core 1.7.0. Check out [Inspire Gateway](https://github.com/PricelessToolkit/Inspire_Gateway) next to this repository at commit `4c98f0678cc702cff58942364d09dba65ae20022`, for its radio protocol header. Use a parent directory with no spaces in its path. From this repository's root:

```sh
inspire_src="$(cd ../Inspire_Gateway/nRF52840/src && pwd)"
arduino-cli compile --fqbn adafruit:nrf52:feather52840 \
  --build-property "compiler.cpp.extra_flags=-I$inspire_src" \
  --output-dir build/rf2407 tools/rf2407
```

The core produces a serial DFU package, `build/rf2407/rf2407.ino.zip`. Flash it with the same `adafruit-nrfutil dfu serial` command as the controller ([Flash](firmware/light_controller/README.md#flash)), with `--package build/rf2407/rf2407.ino.zip`, and confirm the running receiver by sending `ID`.

### Running trials

Close any serial monitors and find both ports with `arduino-cli board list`. One trial:

```sh
.venv/bin/python tools/remote_trial.py --uno /path/to/uno --rx /path/to/receiver \
  --button on --duration-ms 300 --output power-300ms-01.jsonl
```

Each trial checks both boards' identities, records a one-second baseline, waits for the Uno's timed release, and captures two seconds after release. The JSONL file holds both serial streams, host monotonic timestamps and a final completion record. Use a new file name for each attempt. A completed trial with zero frames is a valid quiet observation at this receiver setting. `--group a`, `b` or `c` records the group selected beforehand when you know it; it does not press a group button.

`tools/remote_matrix.py` runs a named block of trials (`pilot`, `all-buttons`, `group`, `long-holds`, `pairing-holds`) and writes one JSONL per trial plus a `manifest.jsonl` under the session directory. It stops at the first incomplete trial; rerunning the same command skips completed trials. `--tag` keeps a repeat of a block in its own directory. `tools/remote_map.py` decodes a session into packets and prints the button map:

```sh
.venv/bin/python tools/remote_matrix.py --uno /path/to/uno --rx /path/to/receiver \
  --block all-buttons --session captures/my-remote
.venv/bin/python tools/remote_map.py captures/my-remote --json captures/my-remote/map.json
```

Raw per-trial captures stay out of git; each session's `manifest.jsonl` and the decoded maps can be tracked.

## The link logging tool

`tools/garage_link.py` works with the controller's [radio link](firmware/light_controller/README.md#the-radio-link). The secondary board is plugged into the computer and prints, on one USB port, the log lines of both boards, framed replies to forwarded `p` commands, and plain console output. The tool records the log lines, sends console commands and summarises the log. It never records a line that fails its check, and never prints a forwarded reply that is incomplete or fails its byte count and CRC. Its only dependency is `pyserial` (see [Logging on the computer](#logging-on-the-computer)).

| Command | Does |
| --- | --- |
| `.venv/bin/python tools/garage_link.py log [--port P]` | Records the secondary's log lines until Control-C |
| `.venv/bin/python tools/garage_link.py send "<command>"` | Sends one console line and prints its reply |
| `.venv/bin/python tools/garage_link.py summary --hours N` | Summarises the last N hours of the log (default 24) |

**Port.** `--port`, otherwise the `GARAGE_LINK_PORT` environment variable, otherwise the only `/dev/cu.usbmodem*` device. With none or several, the tool lists what it found and asks for `--port`. The port runs at 115200. Close any serial monitor first: only one program can hold the port.

**`log`.** Run it with `caffeinate -i` for long recordings so the computer does not sleep. Only one logger runs per checkout (`.garage/link/lock`). Each log line whose CRC-16/KERMIT check and field count are right is appended to the file for the current UTC hour, `.garage/link/YYYY-MM-DDTHH.csv`, as `<UTC receipt time>,<the line as received>`, for example `2026-12-03T09:15:02.481Z,L,S,5,1234,off*9E52`. Lines that fail are skipped and counted. Plain console output such as `link up` is printed in the terminal. If the board is unplugged the logger waits and reopens the port every 2 s; a partial line is dropped, and a `send` waiting on a reply at that moment reports `port lost during reply`. Files whose hour is more than 48 hours old are deleted at start-up and at each hourly rollover. Expect about 25 MB a day for both boards.

The log carries no detector trigger tables, so the logger asks for them itself: at start-up and after each `boot` or `set` row of a unit (one query per unit at a time) it sends `detect show` (secondary) and `p detect show` (primary) and records the answer as a host row, `H,<P|S>,triggers,<source>,<first>,<last>,<t0>,...,<t15>`. If no valid answer arrives nothing is written and logging carries on. At each rollover and at Control-C it also writes `H,-,rejected,<count>`, the lines rejected since the previous such row.

**`send`.** While a logger is running, `send` passes the command to it through `.garage/link/control.sock`, and the logger sends it between its own queries, one command at a time. If the lock is held but the socket cannot be reached (another `send` has the port, or the logger is starting), `send` says so and exits 1. With no logger running, `send` opens the port itself, discards everything the board prints in the first second (output it held from before), sends the command and closes the port afterwards. The logger does the same each time it opens the port, except that valid log lines read in that second are still recorded.

Replies to commands that run on the secondary itself (`status`, `detect show`, a bare `p`) are not framed. The tool returns whatever plain lines arrive until one second of quiet, so such a reply can include unrelated lines the board printed at that moment (for example `link up`, or a late radar result) or miss lines that came later. For anything that must be exact, use the forwarded form (`p ...`), which is framed and checked, or read the log. A local `radar ...` command therefore returns only its first line (`radar command accepted`); the radar's result comes later and appears in the logger's output, or is lost when no logger is running.

A forwarded `p` command is matched to its reply first by a tag and then by number. You type `p status`; the tool writes `p:<tag> status`, with a tag it has never used before in this run (passing your own `p:<tag>` is refused). The secondary answers at once with `R,<n>,sent,<tag>` (accepted as command `<n>`) or `R,0,refused,<tag>,<message>` (not accepted, for example `error no link to primary`). Only lines carrying the command's own tag count. After `R,<n>,sent,<tag>` the tool accepts only frames numbered `<n>`: `R,<n>,begin` ... `R,<n>,end,<bytes>,<CRC>` or `R,<n>,error,<message>`. Any other frame line (a late acceptance or reply for an earlier command, an untagged `R,<n>,sent` or `R,0,error` from someone typing at the console, or another tag) is discarded and counted, and never given to a command. Once a `begin` has been seen, the lines up to that frame's `end` are never shown as plain output or taken as a command's reply, even if the command waiting for it has given up. The next command waits for such a frame to finish, for up to 2 s after its last line. If the frame's end then arrives while a command started after that wait is running, that command fails with `error output from an earlier reply arrived during this command`.

The tool refuses a forwarded command itself if the text after `p ` is empty, longer than 80 characters or not printable ASCII; local commands are limited to 90 characters. Each tag is a random 5-character prefix plus a counter, 8 characters at most. A plain `error ...` line does not end a forwarded command. The reply is printed only when the frame is complete and its byte count and CRC match; otherwise the failure is printed, such as `error no reply from primary` or `reply damaged in transit`. The tool waits 3 s for `sent` (`no response from the secondary (the command may still have been sent)`), then up to 35 s for the reply. A reply over 4096 bytes is refused as `reply too long`. The exit status is 1 for any failure, including a reply that starts with `error` (the reply is still printed), so an unrecognised command, or a refused one such as `p 10`, exits 1 too.

```sh
.venv/bin/python tools/garage_link.py send "p status"
.venv/bin/python tools/garage_link.py send "p detect gate 5 600"
.venv/bin/python tools/garage_link.py send "detect show"
```

**`summary`.** For each board it prints:

- `sec` rows against the seconds they span;
- presence intervals (start, end, trigger gate and energy) and total present time;
- the per-gate maximum of the `sec` peaks over seconds with `present` 0 (the empty-room peaks) beside the latest trigger table. Each empty-room second is judged against the trigger table in effect at that row (the latest host row of its unit, then later `set` rows), and a gate is flagged `ABOVE 75%` when any such second exceeded 75% of the trigger in effect then. The summary lists the stretches of empty-room seconds by the table in effect, with the gates flagged in each; a stretch with no known table (before the first host row, or after `detect defaults`) prints `?`;
- row-counter gaps (a `boot` row restarts the counter, and 65535 to 0 is a wrap, not a gap);
- the latest `stats` row.

It also prints the rejected-line count, the link outages, and two loss figures.

**Link outages** are judged from whether the primary's rows were arriving. The primary makes a `sec` row every second, and its rows reach the logger only over the link, so a primary row received is proof the link was up at that moment. The secondary's logged running time, within the summary window, is the time during which its own per-second `sec` rows were arriving with no gap of more than 5 s between them and no restart. Its rows reach the computer over USB, so any longer gap means it was not being logged: the logger was stopped, the port was reopened, the computer was asleep, or the secondary was unplugged or restarting. Such a gap is not counted at all, neither as link up nor as link down, however short or long it is. Inside the running time the link counts as down wherever no primary row arrived for more than 5 s: between two primary rows further apart, from the start of a running span to its first primary row, from the last primary row to the end of a span, or for a whole span with none. An outage in progress when logging stops is cut there, and if the link is still down when logging resumes a new outage starts there.

So a primary that is powered off, out of range or not answering all read as "link down": the figure says the primary's rows were not arriving, not why. An interruption shorter than about 4 s is not listed as an outage and shows up in the loss figures instead. Outage durations are accurate to within a few seconds.

**Light sequences.** The primary does not answer the secondary while it is sending a light command. Most sequences last under a second and show up as a little poll loss. The JP sequence lasts about 5.5 s (and a held Temperature Down about 5 s), so it appears as a short outage of about 6 or 7 s, marked short in the list. Frequent short outages also cut the common time into pieces and enlarge the uncertainty on the loss figures (below).

The summary prints `link down: <n> outage(s), <total> s of <running> s logged (<percent>%)`, then `of which short (10 s or less): <n>, <t> s`, and the five longest outages with their start times and durations, marked `(at the start of the logged time)` or `(still down at the end of the logged time)` when they touch the edge of a running span, and `short: possibly a light sequence, during which the primary does not answer` when they last 10 s or less. If the link was down for more than 1% of the running time, a line starting `NOTE:` says so. The count of the secondary's own `link lost` rows is printed as a cross-check only; nothing depends on it.

**Loss figures** (`poll loss while linked`, `answer loss while linked`) are computed only over **common time**, so they exclude outages and time a board was off:

- Each unit's `stats` rows are taken in pairs of consecutive rows with no restart between them and at most 150 s apart in uptime (so a 16-bit counter can have wrapped at most once). Rows further apart, after a logger gap or lost rows, make no pair; each unit's summary shows how many were skipped (`stats pairs skipped: n`). During a link outage longer than about 16 s the primary's queue overflows and some of its rows are lost: its pair across the outage is then either longer than 150 s and skipped, or overlaps the outage and is left out (next point).
- Each pair spans the receipt times of its two rows. A pair that overlaps a link outage is left out whole. Common time is the time covered both by a remaining primary pair and by a remaining secondary pair. A stretch where either board was off or restarting, a logger stop of more than a couple of minutes, or a listed link outage therefore has no pair on that side, and is left out of the figures rather than counted as loss. A shorter logger stop can fall inside a pair; because the counters are cumulative, everything that happened during it is still counted, including a link outage the logger could not see, which then appears as loss and not as an outage. Read the loss figures together with the `link down` line.
- Each pair's counter differences (allowing for one 16-bit wrap) are scaled by the share of the pair that lies inside common time, and divided by the common time to give rates per second.
- Poll loss is 1 - (primary's accepted rate) / (secondary's polls rate); answer loss is 1 - (secondary's accepted rate) / (primary's answers rate). The summary prints the common time and the number of separate stretches it falls in.
- Each figure carries an uncertainty, `(+/- x%)`: 30 s of traffic for each separate stretch of common time, divided by the common time and rounded up. It covers the edges of each stretch, where a board stopping or the primary's rows arriving late (normally a fraction of a second after they are made, but up to about 16 s after a link interruption, because its queue holds 16 rows) puts traffic in a pair that the scaling spreads evenly. With 30 minutes of uninterrupted logging it is under 2%. A large uncertainty means outages or restarts broke the common time into many pieces.
- A figure is `n/a` with less than 15 minutes of common time (`n/a (needs 15 minutes of common time, have <n> s)`), or when the rate it divides by is zero. Nothing is clamped: a figure below -2% or above 100% is printed and marked `inconsistent`. Log for at least 20 minutes with both boards running before reading the loss figures.

## Radar range tester (ESP32)

A separate PlatformIO project for trying an LD2420 position before installing the controller. It runs on the original LilyGO TTGO T-Display (ESP32, 135 × 240 ST7789 screen). The display shows presence, reported range, new detection events, and the strongest gate and raw energy when the radar sends energy frames. Over Wi-Fi it sends readings over HTTPS to a relay tool on a computer, which also queues radar commands.

### Wiring

Unplug USB before wiring. Use the signal labels on the LD2420's **J2** connector and the labels next to the TTGO's headers.

| LD2420 J2 | TTGO T-Display |
| --- | --- |
| 3V3 | 3V |
| GND | G |
| OT1 | 32 |
| OT2 | 33 |
| RX | 25 |

Use **3.3 V** for the radar; the board also has a separate 5 V pin. Leave GPIO26 open. The firmware listens on OT1 at 115200 baud and OT2 at 256000 baud, then sends commands on GPIO25 at the matching rate. If readings arrive but commands are never acknowledged, check that J2 RX (between OT1 and OT2) goes to GPIO25. The [LilyGO T-Display pinout](https://github.com/Xinyuan-LilyGO/TTGO-T-Display#pinout) shows the board's pins.

### Build and upload

From the repository root, with PlatformIO Core installed:

```sh
pio run
pio run -t upload
pio device monitor
```

If several USB serial devices are connected, use `pio device list` to find the T-Display's port and pass it to upload with `--upload-port`. The monitor runs at 115200 baud. The first upload replaces the firmware on the board. `sh flash-local.sh <port>` uploads an existing build with PlatformIO's installed esptool, without rebuilding. Close any serial monitor before flashing or provisioning.

`NO DATA` on the screen means the ESP32 has not yet received a supported report, or reporting has stopped. Check power, shared ground, OT1 and OT2 wiring, and that the LD2420 is in simple or energy reporting mode. `CLEAR` means the radar is actively reporting no presence. Range appears when presence is active and a recent range is available.

### Wi-Fi and the relay

With the board on USB, from the repository root:

```sh
python3 tools/garage.py provision
caffeinate -i python3 tools/garage.py serve
```

Provisioning needs `pyserial` and the `openssl` command. It asks for the relay computer's LAN IPv4 address, the 2.4 GHz Wi-Fi network name, and a password entered without echo. It generates a unique certificate and token, then sends the board its Wi-Fi settings and trust certificate over USB. The relay key and token stay in the private, git-ignored `.garage/` directory; keep them out of anything you share. Keep the relay computer on the same LAN at a stable address, powered, awake and running `serve`. If the operating system asks about incoming network connections, allow Python to accept the board's connection.

The board connects out to the relay on TCP port 8443, checks the relay's certificate, and authenticates with its token. It polls for commands over the same connection, so no router port forwarding is needed. Anyone with access to the project folder can read the readings and queue commands from another terminal. A fresh clone has no `.garage/`; to host the relay on another computer, provision the board again with that computer's address.

The screen should show `Relay online`. Check the first samples and the command path:

```sh
python3 tools/garage.py status
python3 tools/garage.py command read
python3 tools/garage.py status
```

Commands are asynchronous: the next poll delivers one, and a later poll saves its result in `.garage/results/`. A successful `read` includes the radar firmware, active range gates, hold time and all gate thresholds. If the firmware supports it, queue `python3 tools/garage.py command mode energy` and confirm that `status` starts showing numbers for `g0` to `g15`.

| Command after `python3 tools/garage.py command` | Result |
| --- | --- |
| `read` | Test the command path and read the radar's firmware and settings |
| `mode energy` or `mode simple` | Change the reporting mode |
| `window MIN MAX HOLD_S` | Set the active gate window and presence hold time |
| `gate N MOVE STILL` | Set one gate's moving and still thresholds |
| `reset-count` | Reset the ESP32's counter and elapsed timer |

Save a `read` result before changing thresholds. Window and gate writes check the module's readback and report any mismatch in the result.

### Running a trial

1. **Range.** Mark several measured distances along the centre of the radar's field of view. Walk into view at each mark and compare the screen reading with the tape measure.
2. **Sensitivity.** Repeat at the same marks while walking, standing still and making small movements. Wait for `CLEAR` between trials. The radar's configured hold time affects how long `PRESENT` stays on after you leave.
3. **False positives.** Start with an empty garage and `CLEAR` on the screen. Tap **BOOT** after start-up to zero the count and timer. Leave the garage empty for a fixed interval and note the final count. Each clear-to-present transition counts once; a detection already active at start-up, reconnect or reset does not count again.

For a 24 to 48 hour baseline, power the ESP32 at the intended location and leave the relay running. The relay appends one sample a second and event rows to `.garage/readings.csv`; gate columns `g0` to `g15` hold raw readings in energy mode. Each row has the relay's receipt time, the device time once its clock has synced, a boot ID and a sequence number. The board buffers roughly 2.5 minutes of ordinary samples in RAM during a connection outage; longer outages leave sequence gaps, and a reboot discards the buffer.

`python3 tools/garage.py note "Walked in from driveway"` records a known activity time. `python3 tools/garage.py summary --hours 24` reports trigger counts, sample counts, missing sequence numbers, and per-gate maximum energy during `CLEAR` samples. USB CSV output is also available at 115200 baud; `pio device monitor --filter log2file` saves it.

## Safety and legal notes

- **Radio rules.** The controller transmits on 2.4 GHz at up to +8 dBm using a proprietary protocol, on 2407 MHz for the lights and 2476 MHz for the link. Operating it within your local radio regulations is your responsibility.
- **No security.** The lights accept any transmitter that sends the right bytes, and the link between the two boards has no encryption or authentication. Anyone nearby with the same code could control the lights or send commands to the boards.
- **No mains wiring.** The lights are switched only by radio, as their remote does. Nothing in this project touches mains wiring.
- **Wrong image, wrong board.** Flashing the primary image to the second board makes it transmit to the lights at power-up. The build names each package after its role, and each board prints its role at start-up; check it.

## Known limitations

The controller manual's [known limitations](firmware/light_controller/README.md#known-limitations) has the full list. In short:

- The link, console, saved settings, logging and the rewritten transmit driver have not run on hardware.
- The compiled-in detector triggers are placeholders; saving settings stalls the board briefly and is unmeasured; the status pixel is untested.
- There is no security on either radio link.
- The board's millisecond clock wraps about every 48.5 days of uptime, and one light or link timeout may then fire early once.
- The fine clock uses RTC2, so RTC2 is reserved and not available to code added to the sketch.
- Replies to commands that run on the secondary itself are not framed, so the logging tool's `send` returns them best-effort; forwarded `p` commands are framed and checked.

## Acknowledgements

This project drew on the work and documentation of others:

- **Inspire Gateway** by PricelessToolkit ([github.com/PricelessToolkit/Inspire_Gateway](https://github.com/PricelessToolkit/Inspire_Gateway)) documents a remote of the same family. Its stored frames confirmed the packet layout, command bytes and CRC found here. The radio address and channel used here are the ones its protocol header, `nRF52840/src/protocols/2ano4_25w2r4g.h`, gives, and the light transmitter's radio configuration in `firmware/light_controller/radio_nrf.cpp` follows the configuration in that header. The codeword table in `firmware/light_controller/remote_frame.h` (and in `tools/remote_map.py`) matches codewords found in that project's stored frames, and was checked against this project's own captures. The capture receiver in `tools/rf2407` is compiled against that header, which is not included in this repository and must be obtained from that project (see [Building the receiver](#building-the-receiver)).
- **ESPHome's LD2420 component documentation** ([esphome.io/components/sensor/ld2420](https://esphome.io/components/sensor/ld2420/)), for the radar module's firmware-specific pinout, baud rates and settings.
- **Hi-Link**, for the HLK-LD2420 module and its [manuals and configuration utility](https://drive.google.com/drive/folders/1IggDH6ejNSOs8EklQbAXcqUI7KENSZLt).
- **Adafruit**, for the nRF52 Arduino core and its bootloader and serial DFU tool, TinyUSB, and the NeoPixel library, which the controller is built and flashed with.
- **The nice!nano and ProMicro nRF52840 board family**, whose build of the Adafruit bootloader the boards carry.
- **LilyGO**, for the [TTGO T-Display](https://github.com/Xinyuan-LilyGO/TTGO-T-Display), and **Bodmer's TFT_eSPI** library, used by the radar range tester.
- **Espressif's Arduino-ESP32 core**, whose Wi-Fi, HTTPS client and preferences libraries the radar range tester's relay code is built on, and **esptool**, which `flash-local.sh` uses to upload it.
- **Arduino CLI** and **PlatformIO**, the build tools, and **pyserial**, used by the Python tools.
- **Nordic Semiconductor's nRF52840 product specification**, for the radio, RTC, clock and flash behaviour the firmware's register-level code relies on.
- **The original Arduino Uno relay sketch** in `References/garage_remote/`, written by the project's author, which pressed the handheld remote's buttons with relays in response to motion sensors and defined the behaviour this controller reproduces. Its header comment comes from Arduino's public-domain Blink example.

## Licence

MIT. See [LICENSE](LICENSE).

The receiver sketch in `tools/rf2407` is compiled against a protocol header from the Inspire Gateway project, which is distributed under the GNU GPL version 3 and is not included in this repository. A binary you build from that sketch contains that project's code and is subject to its licence.
