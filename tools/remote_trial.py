"""Record one labeled, bounded Uno + nRF52840 bench trial."""
import argparse
from contextlib import ExitStack
import json
from pathlib import Path
import time
import uuid

import serial


BUTTONS = "on off confirm brightness_up brightness_down temp_up temp_down cycle nightlight group_a group_b group_c".split()


class Trial:
    def __init__(self, ports, log):
        self.ports = ports
        self.log = log
        self.pending = {board: bytearray() for board in ports}
        self.events = []
        self.frames = 0
        self.last_seq = 0

    def record(self, source, message):
        self.log.write(json.dumps(dict(host_ns=time.monotonic_ns(), source=source, message=message)) + "\n")

    def send(self, board, command):
        self.record("host", f"{board} {command}")
        self.ports[board].write((command + "\n").encode("ascii"))

    def poll(self):
        events = []
        for board, port in self.ports.items():
            buffer = self.pending[board]
            buffer.extend(port.read(min(16384, port.in_waiting)))
            lines = buffer.split(b"\n")
            self.pending[board] = lines.pop()
            if len(self.pending[board]) > 4096:
                raise ValueError(f"{board} line exceeds 4096 bytes")
            for raw in lines:
                line = raw.rstrip(b"\r").decode("ascii")
                self.record(board, line)
                if line.startswith(("ERR", "RF_ERROR")):
                    raise RuntimeError(f"{board} reported {line}")
                if board == "rx" and line.startswith("RF_FRAME "):
                    fields = parse_fields(line)
                    seq = int(fields["seq"])
                    if seq <= self.last_seq:
                        raise RuntimeError("Receiver sequence restarted or repeated")
                    self.last_seq = seq
                    self.frames += 1
                events.append((board, line))
        return events

    def wait(self, seconds, source=None, prefix=""):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            events = self.events + self.poll()
            self.events = []
            for i, (board, line) in enumerate(events):
                if board == source and (line == prefix or line.startswith(prefix + " ")):
                    self.events = events[i + 1:]
                    return line
            time.sleep(0.001)
        if source:
            raise TimeoutError(f"Timed out waiting for {source} {prefix}")


def parse_fields(line):
    return dict(token.split("=", 1) for token in line.split() if "=" in token)


def capture(trial, args, request):
    # An Uno commonly resets when USB serial opens.
    trial.wait(2)
    trial.send("uno", "HELLO")
    trial.wait(3, "uno", "READY relay_bench 1")
    trial.send("uno", "STATUS")
    trial.wait(2, "uno", "IDLE")
    trial.send("rx", "ID")
    trial.wait(3, "rx", "RF_ID role=rf2407")
    trial.send("rx", "CAPTURE OFF")
    trial.wait(5, "rx", "RF_STATUS capture=0")
    trial.frames = trial.last_seq = 0
    try:
        trial.send("rx", "CAPTURE ON")
        trial.wait(3, "rx", "RF_STATUS capture=1")
        trial.wait(1)
        trial.send("uno", f"PRESS {request} {args.button} {args.duration_ms}")
        trial.wait(2, "uno", f"ASSERT {request}")
        release = trial.wait(args.duration_ms / 1000 + 2, "uno", f"RELEASE {request}")
        if release.split()[-1] != "timer":
            raise RuntimeError(f"Unexpected release: {release}")
        trial.wait(2)
        trial.send("rx", "CAPTURE OFF")
        result = parse_fields(trial.wait(5, "rx", "RF_STATUS capture=0"))
        if int(result["dropped"]) or not (int(result["seq"]) == trial.frames == trial.last_seq):
            raise RuntimeError(f"Capture loss: {trial.frames} frames saved, receiver reported {result}")
        return trial.frames
    except BaseException:
        for board, command in (("uno", "STOP"), ("rx", "CAPTURE OFF")):
            try:
                trial.send(board, command)
            except (OSError, serial.SerialException):
                pass
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--uno", required=True)
    parser.add_argument("--rx", required=True)
    parser.add_argument("--button", choices=BUTTONS, required=True)
    parser.add_argument("--duration-ms", type=int, required=True)
    parser.add_argument("--group", default="unknown", choices=["unknown", "a", "b", "c"],
                        help="Previously selected group, recorded as an operator annotation")
    parser.add_argument("--output", type=Path, required=True, help="New JSONL capture file")
    args = parser.parse_args()
    if not 1 <= args.duration_ms <= 15000:
        parser.error("duration must be 1 to 15000 ms")
    if Path(args.uno).resolve() == Path(args.rx).resolve():
        parser.error("select two distinct board ports")
    request = uuid.uuid4().hex
    with ExitStack() as stack:
        log = stack.enter_context(args.output.open("x", encoding="utf-8", buffering=1))
        ports = {name: stack.enter_context(serial.Serial(path, baud, timeout=0, write_timeout=1))
                 for name, path, baud in (("uno", args.uno, 115200), ("rx", args.rx, 921600))}
        trial = Trial(ports, log)
        trial.record("trial", dict(id=request, button=args.button, duration_ms=args.duration_ms,
                                   group=args.group, started_epoch=time.time()))
        try:
            frames = capture(trial, args, request)
        except BaseException as err:
            trial.record("incomplete", str(err))
            raise
        trial.record("complete", dict(frames=frames))
        print(f"{args.output}: relay released, {frames} captured frames")


if __name__ == "__main__":
    main()
