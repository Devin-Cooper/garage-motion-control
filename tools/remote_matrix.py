"""Run a named block of Uno + nRF52840 bench trials, one JSONL capture per trial."""
import argparse
from contextlib import ExitStack
import json
from pathlib import Path
import time
from types import SimpleNamespace
import uuid

import serial

from remote_trial import BUTTONS, Trial, capture

TAP_MS = 300
GROUP_BUTTONS = {"group_a": "a", "group_b": "b", "group_c": "c"}


def expand(rows):
    return [(button, duration) for button, duration, count in rows for _ in range(count)]


def group_block():
    rows = []
    for button in GROUP_BUTTONS:
        rows += [(button, TAP_MS, 1), ("on", TAP_MS, 3), ("off", TAP_MS, 3)]
    return rows + [("group_a", TAP_MS, 1)]


BLOCKS = {
    "pilot": [("on", TAP_MS, 3), ("cycle", TAP_MS, 3)],
    "all-buttons": [row for button in BUTTONS for row in ((button, TAP_MS, 5), (button, 2000, 3))]
                   + [("group_a", TAP_MS, 1)],
    "group": group_block(),
    "long-holds": [(button, 5000, 3) for button in
                   ("brightness_up", "brightness_down", "temp_up", "temp_down")],
    # Reference-sketch style holds. These may change state stored in the remote.
    "pairing-holds": [("confirm", 5000, 3), ("group_a", 15000, 1), ("group_b", 15000, 1),
                      ("group_c", 15000, 1), ("on", 15000, 1), ("group_a", TAP_MS, 1)],
}


def is_complete(path):
    if not path.exists():
        return False
    lines = path.read_text(encoding="utf-8").splitlines()
    return bool(lines) and json.loads(lines[-1])["source"] == "complete"


def next_path(directory, stem):
    """Return (path, already_complete). Incomplete attempts are kept and a retry file is used."""
    attempt = 0
    while True:
        path = directory / (f"{stem}.jsonl" if attempt == 0 else f"{stem}-retry{attempt}.jsonl")
        if is_complete(path):
            return path, True
        if not path.exists():
            return path, False
        attempt += 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--uno", required=True)
    parser.add_argument("--rx", required=True)
    parser.add_argument("--block", choices=BLOCKS, required=True)
    parser.add_argument("--session", type=Path, required=True, help="Session directory for captures")
    parser.add_argument("--group", default="unknown", choices=["unknown", "a", "b", "c"],
                        help="Group selected before this block starts")
    parser.add_argument("--tag", help="Suffix for a repeat run of the same block, kept in its own directory")
    parser.add_argument("--gap-s", type=float, default=1.0, help="Quiet interval between trials")
    parser.add_argument("--dry-run", action="store_true", help="Print the plan and exit")
    args = parser.parse_args()

    plan = expand(BLOCKS[args.block])
    label = f"{args.block}-{args.tag}" if args.tag else args.block
    directory = args.session / label
    if args.dry_run:
        for index, (button, duration) in enumerate(plan, 1):
            print(f"{index:3} {button} {duration} ms")
        return
    directory.mkdir(parents=True, exist_ok=True)
    group = args.group
    counts = {}
    with ExitStack() as stack:
        ports = {name: stack.enter_context(serial.Serial(path, baud, timeout=0, write_timeout=1))
                 for name, path, baud in (("uno", args.uno, 115200), ("rx", args.rx, 921600))}
        manifest = stack.enter_context((args.session / "manifest.jsonl").open("a", encoding="utf-8", buffering=1))
        for index, (button, duration) in enumerate(plan, 1):
            key = (button, duration)
            counts[key] = counts.get(key, 0) + 1
            path, done = next_path(directory, f"{index:03}-{button}-{duration}ms-{counts[key]:02}")
            if done:
                print(f"{index}/{len(plan)} {path.name}: already complete, skipped")
            else:
                request = uuid.uuid4().hex
                with path.open("x", encoding="utf-8", buffering=1) as log:
                    trial = Trial(ports, log)
                    trial.record("trial", dict(id=request, block=label, button=button, duration_ms=duration,
                                               group=group, started_epoch=time.time()))
                    try:
                        frames = capture(trial, SimpleNamespace(button=button, duration_ms=duration), request)
                    except BaseException as err:
                        trial.record("incomplete", str(err))
                        manifest.write(json.dumps(dict(file=str(path), id=request, button=button,
                                                       duration_ms=duration, group=group, result="incomplete",
                                                       error=str(err))) + "\n")
                        raise
                    trial.record("complete", dict(frames=frames))
                manifest.write(json.dumps(dict(file=str(path), id=request, block=label, button=button,
                                               duration_ms=duration, group=group, result="complete",
                                               frames=frames)) + "\n")
                print(f"{index}/{len(plan)} {path.name}: group={group} frames={frames}", flush=True)
                time.sleep(args.gap_s)
            # A skipped, previously completed group press still determines the state.
            group = GROUP_BUTTONS.get(button, group)


if __name__ == "__main__":
    main()
