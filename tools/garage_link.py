#!/usr/bin/env python3
"""Record the garage link's log lines, send console commands, and summarise the log.

The secondary board is plugged into this computer's USB. One serial port carries three kinds of line:

  L,<unit>,<counter>,<uptime_ms>,<kind>[,<field>...]*<CRC>   log rows from both boards
  R,<n>,begin / reply lines / R,<n>,end,<bytes>,<CRC>        a framed reply to a `p` command
  R,<n>,error,<message>                                      a failed `p` command
  R,<n>,sent,<tag> / R,0,refused,<tag>,<message>             a `p:<tag>` line accepted as n / refused
  anything else                                              plain console output

Every forwarded command is written as `p:<tag> <command>` with a tag never used before in this
process. It is accepted only by `R,<n>,sent,<tag>` or refused only by `R,0,refused,<tag>,...` with
its own tag, and then takes only frames numbered n; every other frame line (untagged `R,<n>,sent`
and `R,0,error`, other tags, other numbers) is discarded and counted. The rest of a frame is never
released as plain output. Replies to local commands are not framed: one is whatever plain lines
arrive until 1 s passes without one.

Commands (run with the project's .venv/bin/python, which holds pyserial):

  log [--port P]          record checked log lines to .garage/link/YYYY-MM-DDTHH.csv (UTC hour)
  send "<command>"        send one console line and print its reply
  summary --hours N       presence, empty-room peaks, poll and answer loss and gaps per unit

Stored lines are `<UTC receipt time>,<the line exactly as received>`. Host rows written by the
logger itself use the unit `H`:

  H,<P|S>,triggers,<source>,<first>,<last>,<t0>,...,<t15>   the unit's detector table, asked for
                                                           at start-up and after each boot or set
                                                           row of that unit
  H,-,rejected,<count>                                     lines rejected since the previous such
                                                           row; written at each hourly rollover
                                                           and at shutdown

Control socket (.garage/link/control.sock), used by `send` while a logger is running: the client
sends one request line (the command text and a newline). The logger answers with one status line,
`ok` or `error`, followed by the reply text (for ok) or the error message (for error), and then
closes the connection.
"""
from __future__ import annotations

import argparse
import datetime as dt
import fcntl
import glob
import math
import os
import queue
import re
import secrets
import socket
import sys
import threading
import time
from collections import deque
from pathlib import Path
from typing import Callable, Iterable

ROOT = Path(__file__).resolve().parents[1]
LINK = ROOT / ".garage" / "link"
LOCK_NAME = "lock"
SOCKET_NAME = "control.sock"
BAUD = 115200
KEEP_HOURS = 48
UTC = dt.timezone.utc

FIELD_COUNTS: dict[str, int] = {"sec": 18, "on": 2, "off": 0, "radar": 1, "light": 3, "link": 1,
                                "set": 1, "stats": 13, "boot": 3}
STATS_NAMES = ["accepted", "answers", "rej_length", "rej_version", "rej_kind", "rej_check", "stale",
               "queue_dropped", "rssi", "polls", "crc_rejects", "link_faults", "retired"]
MIN_LOSS_COVER_S = 900  # common time (both units' stats-row pairs) needed for a loss figure
EDGE_UNCERTAINTY_S = 30  # traffic misattributed at each edge of a common stretch, at most, in seconds
# No primary row for longer than this while the secondary is logged: the link is down. Also the
# longest gap (receipt time) between consecutive sec rows of one logged running span: a longer gap
# in the secondary's own rows, which reach the logger over USB, means it was not being logged.
LINK_GAP_S = 5
SHORT_OUTAGE_S = 10  # an outage that prints as this or less may be a light sequence (the primary is deaf)
SHORT_HINT = "short: possibly a light sequence, during which the primary does not answer"
OUTAGES_LISTED = 5
MAX_PAIR_UPTIME_MS = 150000  # two stats rows further apart than this (2 x 60 s plus slack) make no pair
INCONSISTENT_BELOW = -0.02  # a loss under this (or over 100%) cannot be a real loss and is marked
SOURCES = ("defaults", "overrides", "saved")
GATES = 16

HOURLY = re.compile(r"(\d{4}-\d{2}-\d{2}T\d{2})\.csv")
CHECK = re.compile(r"[0-9A-F]{4}")
DECIMAL = re.compile(r"[0-9]{1,10}")
PRINTABLE = re.compile(r"[\x20-\x7e]*")
BEGIN = re.compile(r"R,([0-9]{1,5}),begin")
END = re.compile(r"R,([0-9]{1,5}),end,([0-9]{1,5}),([0-9A-F]{4})")
ERROR = re.compile(r"R,([0-9]{1,5}),error,(.*)")
SENT = re.compile(r"R,([0-9]{1,5}),sent(?:,([0-9A-Za-z]{1,8}))?")
REFUSED = re.compile(r"R,0,refused,([0-9A-Za-z]{1,8}),(.*)")
TAG_DIGITS = "0123456789abcdefghijklmnopqrstuvwxyz"
ESCAPED = re.compile(r" +[RL],")


def crc16_kermit(data: bytes) -> int:
    """CRC-16/KERMIT: reflected polynomial 0x8408, initial value 0, no final XOR."""
    crc = 0
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    return crc


def parse_log_line(line: str) -> dict | None:
    """The row in a log line, or None unless its shape, check and field count are all right."""
    if not PRINTABLE.fullmatch(line) or line.count("*") != 1:
        return None
    body, _, check = line.partition("*")
    if not CHECK.fullmatch(check) or int(check, 16) != crc16_kermit(body.encode("ascii")):
        return None
    parts = body.split(",")
    if len(parts) < 5 or parts[0] != "L" or parts[1] not in ("P", "S"):
        return None
    if not DECIMAL.fullmatch(parts[2]) or not DECIMAL.fullmatch(parts[3]):
        return None
    counter, uptime = int(parts[2]), int(parts[3])
    kind = parts[4]
    if counter > 0xFFFF or uptime > 0xFFFFFFFF or kind not in FIELD_COUNTS:
        return None
    fields = parts[5:]
    if len(fields) != FIELD_COUNTS[kind]:
        return None
    return {"unit": parts[1], "counter": counter, "uptime_ms": uptime, "kind": kind, "fields": fields}


def receipt_time(when: dt.datetime) -> str:
    return when.strftime("%Y-%m-%dT%H:%M:%S.") + f"{when.microsecond // 1000:03d}Z"


def utc_now() -> dt.datetime:
    return dt.datetime.now(UTC)


class HourlyWriter:
    """Appends `<UTC receipt time>,<line>` to the file for the current UTC hour, flushing each line.

    before_rollover returns lines to append to the finishing hour's file; after_rollover is called
    with the time once the next hour is current. tick() rolls over without a line, so rollover
    happens even before the first line is written. A file error never raises: the line is dropped,
    counted in write_errors, and the file is reopened for the next line.
    """

    def __init__(self, directory: Path, clock: Callable[[], dt.datetime] = utc_now,
                 before_rollover: Callable[[], Iterable[str]] | None = None,
                 after_rollover: Callable[[dt.datetime], object] | None = None):
        self.directory = directory
        self.clock = clock
        self.before_rollover = before_rollover
        self.after_rollover = after_rollover
        self.write_errors = 0
        self._name: str | None = None  # the current hour's file name
        self._file = None

    def write(self, line: str) -> None:
        now = self.clock()
        self._roll(now)
        self._append(now, line)

    def tick(self) -> None:
        self._roll(self.clock())

    def close(self) -> None:
        file, self._file = self._file, None
        if file is not None:
            try:
                file.close()
            except OSError:
                self.write_errors += 1

    def _append(self, now: dt.datetime, line: str) -> None:
        try:
            if self._file is None:
                self._file = (self.directory / self._name).open("a", encoding="ascii", errors="replace")
            self._file.write(receipt_time(now) + "," + line + "\n")
            self._file.flush()
        except OSError:
            self.write_errors += 1
            self.close()

    def _roll(self, now: dt.datetime) -> None:
        name = now.strftime("%Y-%m-%dT%H.csv")
        if self._name is None:
            self._name = name
            return
        if name == self._name:
            return
        for extra in (self.before_rollover() if self.before_rollover else ()):
            self._append(now, extra)
        self.close()
        self._name = name
        if self.after_rollover:
            self.after_rollover(now)

def prune(directory: Path, now: dt.datetime, keep_hours: int = KEEP_HOURS) -> list[Path]:
    """Deletes hourly files whose hour is more than keep_hours before the current hour."""
    current = now.astimezone(UTC).replace(minute=0, second=0, microsecond=0)
    deleted = []
    for path in sorted(directory.iterdir()):
        match = HOURLY.fullmatch(path.name)
        if not match or not path.is_file():
            continue
        try:
            hour = dt.datetime.strptime(match.group(1), "%Y-%m-%dT%H").replace(tzinfo=UTC)
        except ValueError:
            continue
        if current - hour > dt.timedelta(hours=keep_hours):
            path.unlink()
            deleted.append(path)
    return deleted


class LineReader:
    """Bytes in, complete lines out. Lines end in \\n (a trailing \\r is removed) and are decoded as
    ASCII; an undecodable byte becomes U+FFFD so later checks reject the line. A line longer than
    max_line bytes is discarded up to the next newline and counted in `overlong`."""

    def __init__(self, max_line: int = 512):
        self.max_line = max_line
        self.overlong = 0
        self._buffer = bytearray()
        self._discarding = False

    def feed(self, data: bytes) -> list[str]:
        lines = []
        self._buffer += data
        while True:
            end = self._buffer.find(b"\n")
            if end < 0:
                break
            raw = bytes(self._buffer[:end])
            del self._buffer[:end + 1]
            if self._discarding:
                self._discarding = False
                continue
            if len(raw) > self.max_line:
                self.overlong += 1
                continue
            if raw.endswith(b"\r"):
                raw = raw[:-1]
            lines.append(raw.decode("ascii", errors="replace"))
        if self._discarding:
            self._buffer.clear()
        elif len(self._buffer) > self.max_line:
            self.overlong += 1
            self._discarding = True
            self._buffer.clear()
        return lines

    def reset(self) -> None:
        """Drops any partial line (the port went away mid-line)."""
        self._buffer.clear()
        self._discarding = False


HELD_DISCARD = 1.0  # seconds of output dropped after opening the port, before the first command
DAMAGED = "reply damaged in transit"
REPLY_LIMIT = 4096


class ReplyCollector:
    """Follows the framed reply lines. feed() returns ("ok", text) or ("error", message) when a
    reply ends, ("sent", "") for `R,<n>,sent[,<tag>]`, ("refused", message) for
    `R,0,refused,<tag>,<message>`, otherwise None; `number` and `tag` then say which frame and tag
    the result belongs to. Log lines (`L,`) are never part of a reply.

    Once a `begin` has been seen, every following non-log line is frame content until that frame's
    `end` or the next `R,` line: kept while the reply is open, otherwise skipped (for at most
    REPLY_LIMIT bytes). A reply over REPLY_LIMIT bytes ends as ("error", "reply too long"), and
    reset() turns an open reply into the skipped state, so the remainder of a frame is never
    released as plain output."""

    def __init__(self):
        self.number: int | None = None
        self.tag: str | None = None
        self._open: int | None = None
        self._lines: list[str] = []
        self._size = 0
        self._skipping: int | None = None
        self._skipped = 0
        self.released: int | None = None  # the frame given up on by release(), until its end

    @property
    def is_open(self) -> bool:
        return self._open is not None

    def claims(self, line: str) -> bool:
        """True for a line the collector consumes: a frame line, or any non-log line in a reply."""
        if line.startswith("L,"):
            return False
        return self.busy or line.startswith("R,")

    @property
    def busy(self) -> bool:
        """True while lines are taken as frame content (kept or skipped)."""
        return self.is_open or self._skipping is not None

    def feed(self, line: str) -> tuple[str, str] | None:
        self.tag = None
        if line.startswith("L,"):
            return None
        if not line.startswith("R,"):
            if self._skipping is not None:
                self._skipped += len(line) + 1
                if self._skipped > REPLY_LIMIT:
                    self._skipping = None
            elif self.is_open:
                self._lines.append(line)
                self._size += len(line) + 1
                if self._size > REPLY_LIMIT:
                    self._skipping, self._skipped = self._open, 0
                    return self._close(self._open, ("error", "reply too long"))
            return None
        skipped, self._skipping = self._skipping, None
        begin = BEGIN.fullmatch(line)
        if begin:
            self.released = None
            interrupted = self._close(self._open, ("error", "reply interrupted")) if self.is_open else None
            self._open = int(begin.group(1))
            self._lines, self._size = [], 0
            return interrupted
        sent = SENT.fullmatch(line)
        if sent:
            self.number, self.tag = int(sent.group(1)), sent.group(2)
            return ("sent", "")
        refused = REFUSED.fullmatch(line)
        if refused:
            self.number, self.tag = 0, refused.group(1)
            return ("refused", refused.group(2))
        error = ERROR.fullmatch(line)
        if error:
            self._reset()
            self.number = int(error.group(1))
            return ("error", error.group(2))
        end = END.fullmatch(line)
        if end and not self.is_open and int(end.group(1)) == self.released:
            # The end of a frame given up on: the lines before it were its tail, read as plain.
            self.released = None
            self.number = int(end.group(1))
            return ("tail", "")
        if end and int(end.group(1)) == skipped:
            return None  # the end of a reply already reported as too long
        if end and self.is_open and int(end.group(1)) == self._open:
            return self._close(self._open, self._check(int(end.group(2)), int(end.group(3), 16)))
        if end and self.is_open:
            return self._close(self._open, ("error", "reply end does not match its begin"))
        if end:
            self.number = int(end.group(1))
            return ("error", "reply end without its begin")
        # An unescaped frame line that is not a valid one: the open reply cannot be trusted.
        return self._close(self._open, ("error", DAMAGED)) if self.is_open else None

    def abort(self) -> tuple[str, str] | None:
        """Ends an open reply because the port went away (nothing more of it can arrive)."""
        if not self.is_open:
            self._skipping = None
            return None
        return self._close(self._open, ("error", "port lost during reply"))

    def reset(self) -> None:
        """Ends an open reply without a result; the rest of its lines are skipped, not released."""
        if self.is_open:
            self._skipping, self._skipped = self._open, 0
        self._reset()

    def release(self) -> None:
        """Stops treating lines as frame content (used once a frame's end is judged lost). The
        frame's number is remembered, so if its end does arrive feed() reports ("tail", "")."""
        number = self._open if self._open is not None else self._skipping
        if number is not None:
            self.released = number
        self._reset()
        self._skipping = None

    def _check(self, length: int, crc: int) -> tuple[str, str]:
        lines = [line[1:] if ESCAPED.match(line) else line for line in self._lines]
        text = "".join(line + "\n" for line in lines)
        try:
            data = text.encode("ascii")
        except UnicodeEncodeError:
            return ("error", DAMAGED)
        if len(data) != length or crc16_kermit(data) != crc:
            return ("error", DAMAGED)
        return ("ok", text)

    def _reset(self) -> None:
        self._open = None
        self._lines, self._size = [], 0

    def _close(self, number, result):
        self._reset()
        self.number = number
        return result

def parse_trigger_reply(text: str) -> dict | None:
    """The detector settings in a `detect show` reply, or None if any part is missing or wrong."""
    found: dict[str, str] = {}
    for line in text.splitlines():
        key, sep, value = line.partition("=")
        if sep and key in ("source", "range", "trigger_g0_to_g15"):
            if key in found:
                return None
            found[key] = value
    if set(found) != {"source", "range", "trigger_g0_to_g15"} or found["source"] not in SOURCES:
        return None
    bounds = found["range"].split("-")
    triggers = found["trigger_g0_to_g15"].split(",")
    if len(bounds) != 2 or len(triggers) != GATES:
        return None
    if not all(re.fullmatch(r"[0-9]{1,5}", item) for item in bounds + triggers):
        return None
    first, last = int(bounds[0]), int(bounds[1])
    values = [int(item) for item in triggers]
    if not 0 <= first <= last < GATES or not all(1 <= value <= 65535 for value in values):
        return None
    return {"source": found["source"], "first": first, "last": last, "triggers": values}


def trigger_host_row(unit: str, settings: dict) -> str:
    return (f"H,{unit},triggers,{settings['source']},{settings['first']},{settings['last']}," +
            ",".join(str(value) for value in settings["triggers"]))


class TagSource:
    """Link tags for forwarded commands: a random 5-character base-36 prefix and a base-36 counter
    of up to 3 characters (8 in all, the firmware's limit). When the counter would need a fourth
    character a new prefix, not used before in this process, is drawn and the counter restarts.
    A tag is never reused in a run; across processes, a reuse needs the same 5 random characters."""

    COUNTER_DIGITS = 3

    def __init__(self, prefix: str | None = None, random_prefix: Callable[[], str] | None = None):
        self._random_prefix = random_prefix or (lambda: "".join(secrets.choice(TAG_DIGITS) for _ in range(5)))
        self._used: set[str] = set()
        self.prefix = prefix if prefix is not None else self._new_prefix()
        self._used.add(self.prefix)
        self.count = 0

    def _new_prefix(self) -> str:
        while True:
            prefix = self._random_prefix()
            if prefix not in self._used:
                return prefix

    def next(self) -> str:
        if self.count + 1 >= 36 ** self.COUNTER_DIGITS:
            self.prefix = self._new_prefix()
            self._used.add(self.prefix)
            self.count = 0
        self.count += 1
        value, digits = self.count, ""
        while value:
            value, digit = divmod(value, 36)
            digits = TAG_DIGITS[digit] + digits
        return self.prefix + digits


TAGS = TagSource()


class Command:
    """One console line to send, and what to call with ("ok", text) or ("error", message).

    A forwarded command (`p <command>`) is written to the port as `p:<link tag> <command>` with a
    tag never used before in this process."""

    def __init__(self, text: str, on_done: Callable[[str, str], object], tag: str | None = None):
        self.text = text
        self.on_done = on_done
        self.tag = tag  # what the caller uses the command for (trigger queries)
        self.forwarded = text.startswith("p ")  # a bare `p` is a local command
        self.link_tag = TAGS.next() if self.forwarded else None
        self.wire = f"p:{self.link_tag} {text[2:]}" if self.forwarded else text
        self.number: int | None = None  # the secondary's command number, from `R,<n>,sent,<tag>`


class CommandRunner:
    """Sends one command at a time and ties framed replies to the command that caused them.

    A forwarded (`p `) command first waits up to SENT_LIMIT seconds for `R,0,refused,<tag>,...`
    (not accepted) or `R,<n>,sent,<tag>` (accepted as number n), both carrying its own link tag,
    then up to P_LIMIT seconds for frame n's reply or error line. Any other frame result (untagged
    or other-tag `sent`, `R,0,error`, other numbers) is discarded and counted in stray_frames. A
    local command ends after LOCAL_QUIET seconds without a plain line, once it has had at least one
    plain line or LOCAL_LIMIT seconds have passed. Local replies are not framed.

    No command is started while the collector is taking lines as frame content, so the rest of a
    frame cannot become a command's output; after HOLD_LIMIT seconds the frame's end is judged lost
    and the collector is released.
    """

    SENT_LIMIT = 3.0
    P_LIMIT = 35.0
    LOCAL_QUIET = 1.0
    LOCAL_LIMIT = 3.0
    HOLD_LIMIT = 2.0

    def __init__(self, clock: Callable[[], float], collector: ReplyCollector):
        self.clock = clock
        self.collector = collector
        self.queue: deque[Command] = deque()
        self.current: Command | None = None
        self.stray_frames = 0
        self._started = 0.0
        self._last = 0.0
        self._lines: list[str] = []
        self._held_since: float | None = None
        self._frame_activity: float | None = None
        self._after_release = False  # the command in flight was started by releasing a frame

    def submit(self, command: Command) -> None:
        self.queue.append(command)

    def next_to_send(self) -> Command | None:
        """Starts the next command if none is in flight; the caller writes it to the port."""
        if self.current is not None or not self.queue:
            return None
        released = False
        if self.collector.busy:
            now = self.clock()
            if self._held_since is None:
                self._held_since = now
            since = max(self._held_since, self._frame_activity or self._held_since)
            if now - since < self.HOLD_LIMIT:
                return None
            self.collector.release()
            released = True
        self._held_since = None
        self._after_release = released
        self.current = self.queue.popleft()
        self._started = self._last = self.clock()
        self._lines = []
        return self.current

    def plain_line(self, line: str) -> bool:
        """Offers a plain console line; True if it belongs to the local command in flight."""
        if self.current is None or self.current.forwarded:
            return False
        if len(self._lines) < 200:
            self._lines.append(line)
        self._last = self.clock()
        return True

    def frame_activity(self, busy: bool) -> None:
        """Called for every line the collector took: restarts the hold clock while a frame is
        being taken, and ends the hold once no frame is."""
        if busy:
            self._frame_activity = self.clock()
        else:
            self._held_since = None

    def frame_result(self, result: tuple[str, str], number: int | None, tag: str | None = None) -> bool:
        """Gives a frame result to the forwarded command it belongs to; otherwise counts it stray."""
        status, text = result
        command = self.current
        if status == "tail":
            # A released frame's end: lines read as plain just before it were that frame's tail.
            # A forwarded command is checked by its own frame, so only a local reply can be wrong.
            self.stray_frames += 1
            if command is not None and not command.forwarded and self._after_release:
                self._finish("error", "error output from an earlier reply arrived during this command")
            return False
        if command is not None and command.forwarded:
            if command.number is None:
                if status == "sent" and tag == command.link_tag and number is not None and number > 0:
                    command.number = number
                    self._started = self.clock()
                    return True
                if status == "refused" and tag == command.link_tag:
                    self._finish("error", text, reset=False)
                    return True
            elif number == command.number and status in ("ok", "error"):
                self._finish(status, text, reset=False)
                return True
        self.stray_frames += 1
        return False

    def tick(self) -> None:
        if self.current is None:
            return
        now = self.clock()
        if self.current.forwarded:
            if self.current.number is None and now - self._started >= self.SENT_LIMIT:
                self._finish("error", "error no response from the secondary (the command may still have been sent)")
            elif self.current.number is not None and now - self._started >= self.P_LIMIT:
                self._finish("error", f"error no framed reply within {self.P_LIMIT:.0f} s")
        elif now - self._last >= self.LOCAL_QUIET and (self._lines or now - self._started >= self.LOCAL_LIMIT):
            self._finish("ok", "".join(line + "\n" for line in self._lines))

    def fail_all(self, message: str) -> None:
        if self.current is not None:
            self._finish("error", message)
        while self.queue:
            self.queue.popleft().on_done("error", message)

    def _finish(self, status: str, text: str, reset: bool = True) -> None:
        command, self.current = self.current, None
        self._lines = []
        if command.forwarded and reset:
            # It ended without its own frame: nothing may stay open, and any later frame with its
            # number is discarded by the number rule.
            self.collector.reset()
        command.on_done(status, text)


def route_line(line: str, collector: ReplyCollector, runner: CommandRunner) -> str:
    """Where a console line goes: "log", "reply" (frame or command output) or "plain"."""
    if line.startswith("L,"):
        return "log"
    if collector.claims(line):
        result = collector.feed(line)
        runner.frame_activity(collector.busy)
        if result is not None:
            runner.frame_result(result, collector.number, collector.tag)
        return "reply"
    return "reply" if runner.plain_line(line) else "plain"


class Logger:
    """The logging loop over a port from port_factory. step() does one bounded unit of work.

    For discard_seconds after each port open nothing is written and only valid log lines are kept
    (they check themselves); everything else, such as output the board held from an earlier session
    or the middle of a frame, is dropped, and the partial line at the end of the second with it.
    """

    REOPEN_DELAY = 2.0
    TRIGGER_QUERIES = (("S", "detect show"), ("P", "p detect show"))

    def __init__(self, directory: Path, port_factory: Callable[[], object], *,
                 clock: Callable[[], float] = time.monotonic, sleep: Callable[[float], None] = time.sleep,
                 wallclock: Callable[[], dt.datetime] = utc_now, query_on_open: bool = True,
                 requests: queue.Queue | None = None, out=None, discard_seconds: float = HELD_DISCARD):
        directory.mkdir(parents=True, exist_ok=True)
        self.directory = directory
        self.port_factory = port_factory
        self.clock = clock
        self.sleep = sleep
        self.wallclock = wallclock
        self.query_on_open = query_on_open
        self.requests = requests
        self.out = out if out is not None else sys.stdout
        self.writer = HourlyWriter(directory, wallclock, self._rejected_rows, self._pruned)
        self.reader = LineReader()
        self.collector = ReplyCollector()
        self.runner = CommandRunner(clock, self.collector)
        self.port = None
        self.reopen_at = clock()
        self.rejected = 0
        self._overlong_seen = 0
        self._last_problem = None
        self.discard_seconds = discard_seconds
        self._discard_until: float | None = None
        prune(directory, wallclock())

    def submit(self, text: str, on_done: Callable[[str, str], object]) -> None:
        self.runner.submit(Command(text, on_done))

    def step(self) -> None:
        self._take_requests()
        if self.port is None:
            self.writer.tick()  # rollover rows and pruning continue while the board is unplugged
            self._open()
            return
        discarding = self._discard_until is not None
        if discarding and self.clock() >= self._discard_until:
            self._discard_until, discarding = None, False
            self.reader.reset()  # a line cut at the end of the second is not joined to what follows
        command = None if discarding else self.runner.next_to_send()
        try:
            if command is not None:
                self.port.write((command.wire + "\n").encode("ascii"))
            data = self.port.read(4096)
        except OSError as error:
            self._lost(error)
            return
        for line in self.reader.feed(data):
            if not discarding:
                self._handle(line)
            elif line.startswith("L,"):
                self._handle(line)  # a valid log line is kept even now; a damaged one is counted
        self.rejected += self.reader.overlong - self._overlong_seen
        self._overlong_seen = self.reader.overlong
        self.runner.tick()
        self.writer.tick()

    def close(self) -> None:
        self.runner.fail_all("error logger stopped")
        while self.requests is not None and not self.requests.empty():
            self.requests.get_nowait()[1]("error", "error logger stopped")
        self.writer.write(f"H,-,rejected,{self.rejected}")
        self.rejected = 0
        self.writer.close()
        self._say(f"stopped; stray frames discarded: {self.runner.stray_frames}, "
                  f"file write errors: {self.writer.write_errors}")
        if self.port is not None:
            self._close_port()

    def _say(self, text: str) -> None:
        self.out.write(text + "\n")
        self.out.flush()

    def _open(self) -> None:
        now = self.clock()
        if now < self.reopen_at:
            self.sleep(self.reopen_at - now)
            return
        try:
            self.port = self.port_factory()
        except (OSError, ValueError) as error:
            if str(error) != self._last_problem:
                self._say(f"port not available, retrying every {self.REOPEN_DELAY:.0f} s: {error}")
                self._last_problem = str(error)
            self.reopen_at = self.clock() + self.REOPEN_DELAY
            return
        self._last_problem = None
        self._discard_until = self.clock() + self.discard_seconds
        self._say("port open")
        if self.query_on_open:
            for unit, _ in self.TRIGGER_QUERIES:
                self._query_triggers(unit)

    def _lost(self, error: Exception) -> None:
        self._say(f"port lost: {error}")
        self._close_port()
        self.reader.reset()
        result = self.collector.abort()
        if result is not None:
            self.runner.frame_result(result, self.collector.number)
        self.runner.fail_all("error port lost")
        self.reopen_at = self.clock() + self.REOPEN_DELAY

    def _close_port(self) -> None:
        try:
            self.port.close()
        except OSError:
            pass
        self.port = None

    def _handle(self, line: str) -> None:
        where = route_line(line, self.collector, self.runner)
        if where == "plain":
            self._say(line)
        elif where == "log":
            row = parse_log_line(line)
            if row is None:
                self.rejected += 1
                return
            self.writer.write(line)
            if row["kind"] in ("boot", "set"):
                self._query_triggers(row["unit"])  # the table may have changed: ask for it again

    def _query_triggers(self, unit: str) -> None:
        tag = "triggers " + unit
        if any(command.tag == tag for command in self.runner.queue):
            return  # one already waiting will see the current settings
        text = dict(self.TRIGGER_QUERIES)[unit]

        def done(status: str, reply: str) -> None:
            settings = parse_trigger_reply(reply) if status == "ok" else None
            if settings is not None:
                self.writer.write(trigger_host_row(unit, settings))

        self.runner.submit(Command(text, done, tag))

    def _take_requests(self) -> None:
        while self.requests is not None:
            try:
                text, reply = self.requests.get_nowait()
            except queue.Empty:
                return
            if self.port is None:
                reply("error", "error the logger has no port open")
            else:
                self.runner.submit(Command(text, reply))

    def _rejected_rows(self) -> list[str]:
        rows = [f"H,-,rejected,{self.rejected}"]
        self.rejected = 0
        return rows

    def _pruned(self, now: dt.datetime) -> None:
        for path in prune(self.directory, now):
            self._say(f"deleted {path.name}")


def exchange(port, text: str, clock: Callable[[], float] = time.monotonic) -> tuple[str, str]:
    """Sends one command on a port nobody else is using and waits for its reply. Everything read in
    the first HELD_DISCARD seconds (output the board held from an earlier session) is dropped."""
    reader, collector = LineReader(), ReplyCollector()
    runner = CommandRunner(clock, collector)
    results: list[tuple[str, str]] = []
    runner.submit(Command(text, lambda status, reply: results.append((status, reply))))
    try:
        opened = clock()
        while clock() - opened < HELD_DISCARD:
            port.read(4096)
        reader.reset()
        command = runner.next_to_send()
        port.write((command.wire + "\n").encode("ascii"))
        while not results:
            for line in reader.feed(port.read(4096)):
                route_line(line, collector, runner)
            runner.tick()
    except OSError as error:
        result = collector.abort()
        if result is not None:
            runner.frame_result(result, collector.number)
        runner.fail_all(f"error port lost: {error}")
    return results[0]

FORWARD_LIMIT = 80
LOCAL_LIMIT = 90


def validate_command(text: str) -> str:
    """The command if the tool may write it; ValueError with the reason otherwise."""
    if "\n" in text or "\r" in text:
        raise ValueError("A command must be one line (no newline or carriage return)")
    if text.startswith("p:"):
        raise ValueError("Send p <command>; the tool adds its own p:<tag> prefix")
    if not PRINTABLE.fullmatch(text):
        raise ValueError("A command must be printable ASCII")
    if text.startswith("p "):
        forwarded = text[2:]
        if not forwarded.strip():
            raise ValueError("The forwarded command after `p ` is empty")
        if len(forwarded) > FORWARD_LIMIT:
            raise ValueError(f"A forwarded command is at most {FORWARD_LIMIT} characters after `p ` "
                             f"(this one is {len(forwarded)})")
        return text
    if not text.strip():
        raise ValueError("The command is empty")
    if len(text) > LOCAL_LIMIT:
        raise ValueError(f"A local command is at most {LOCAL_LIMIT} characters")
    return text


def choose_port(port: str | None, environ, candidates: Callable[[], list[str]] | None = None) -> str:
    """--port, else GARAGE_LINK_PORT, else the only /dev/cu.usbmodem* device."""
    if port:
        return port
    if environ.get("GARAGE_LINK_PORT"):
        return environ["GARAGE_LINK_PORT"]
    found = candidates() if candidates else sorted(glob.glob("/dev/cu.usbmodem*"))
    if len(found) == 1:
        return found[0]
    listed = ", ".join(found) if found else "none"
    raise ValueError(f"Cannot choose the secondary's port (found: {listed}). Pass --port or set "
                     "GARAGE_LINK_PORT.")


class SerialPort:
    """The secondary's USB port through pyserial: read(n) waits at most 0.5 s."""

    def __init__(self, name: str):
        try:
            import serial
        except ImportError:
            raise ValueError("pyserial is missing; run this tool with .venv/bin/python") from None
        self._serial = serial.Serial(name, BAUD, timeout=0.5, write_timeout=2)

    def read(self, n: int) -> bytes:
        data = self._serial.read(1)
        if data:
            waiting = self._serial.in_waiting
            if waiting:
                data += self._serial.read(min(waiting, n - 1))
        return data

    def write(self, data: bytes) -> None:
        self._serial.write(data)
        self._serial.flush()

    def close(self) -> None:
        self._serial.close()


class ControlServer:
    """Accepts `send` requests on a Unix socket and queues (text, reply) for the logger loop."""

    def __init__(self, path: Path, requests: queue.Queue):
        self.path = path
        self.requests = requests
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.bind(str(path))
        os.chmod(path, 0o600)
        self.sock.listen(8)
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    def close(self) -> None:
        self.sock.close()
        self.path.unlink(missing_ok=True)

    def _serve(self) -> None:
        while True:
            try:
                connection, _ = self.sock.accept()
            except OSError:
                return
            try:
                connection.settimeout(5)
                data = b""
                while b"\n" not in data and len(data) <= 1024:
                    chunk = connection.recv(1024)
                    if not chunk:
                        break
                    data += chunk
                text = validate_command(data.partition(b"\n")[0].decode("ascii"))
            except (OSError, UnicodeError, ValueError) as error:
                respond(connection, "error", f"error {error}")
                continue
            self.requests.put((text, lambda status, reply, c=connection: respond(c, status, reply)))


def respond(connection: socket.socket, status: str, text: str) -> None:
    try:
        connection.sendall((status + "\n" + text).encode("ascii", errors="replace"))
    except OSError:
        pass
    finally:
        connection.close()


def send_via_socket(path: Path, text: str, timeout: float = 120.0) -> tuple[str, str]:
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
        client.settimeout(timeout)
        try:
            client.connect(str(path))
        except OSError:
            return ("error", "a logger or another send holds the port but its control socket is not available")
        try:
            client.sendall((text + "\n").encode("ascii"))
            data = b""
            while chunk := client.recv(4096):
                data += chunk
        except socket.timeout:
            return ("error", f"error the logger did not answer within {timeout:.0f} s")
    status, _, body = data.decode("ascii", errors="replace").partition("\n")
    if status not in ("ok", "error"):
        return ("error", "error malformed answer from the logger")
    return (status, body)


def _parse_receipt(text: str) -> dt.datetime | None:
    try:
        return dt.datetime.strptime(text, "%Y-%m-%dT%H:%M:%S.%fZ").replace(tzinfo=UTC)
    except ValueError:
        return None


class _Unit:
    def __init__(self):
        self.rows = 0
        self.first_seen: dt.datetime | None = None
        self.last_seen: dt.datetime | None = None
        self.sec_rows = 0
        self.first_sec: dt.datetime | None = None
        self.last_sec: dt.datetime | None = None
        self.empty_peaks: list[int | None] = [None] * GATES
        self.intervals: list[dict] = []
        self.open: dict | None = None
        self.previous_counter: int | None = None
        self.previous_uptime: int | None = None
        self.gaps = 0
        self.missing_rows = 0
        self.stats: dict | None = None
        self.stats_at: dt.datetime | None = None
        self.previous_stats: dict | None = None
        self.previous_stats_uptime: int | None = None
        self.previous_stats_when: dt.datetime | None = None
        self.stats_deltas = {"accepted": 0, "answers": 0, "polls": 0}  # summed over the valid pairs
        self.stats_pair_list: list[dict] = []  # {"start", "end" (receipt times), "deltas"} per valid pair
        self.stats_skipped = 0  # consecutive rows of one boot too far apart in uptime to make a pair
        self.previous_sec_when: dt.datetime | None = None
        # Logged running spans: [first, last] receipt times of runs of sec rows of one boot, consecutive
        # rows at most LINK_GAP_S apart. Time outside them (board off, restarting, logger stopped, port
        # reopened, computer asleep) is not running time.
        self.spans: list[list[dt.datetime]] = []
        self.received: list[dt.datetime] = []  # receipt time of every row of this unit in the window
        self.link_lost_rows = 0  # `link lost` rows seen; a cross-check only, nothing depends on it
        self.settings: dict | None = None  # the trigger table in effect, or None if unknown
        self._table = 0  # changes whenever the table in effect changes
        self.periods: list[dict] = []  # empty-room seconds grouped by the table in effect for them
        self.flagged: set[int] = set()

    def set_table(self, settings: dict | None) -> None:
        self.settings = settings
        self._table += 1

    def apply_setting(self, text: str) -> None:
        words = text.split()
        if words == ["defaults"]:
            self.set_table(None)
        elif self.settings is not None and len(words) == 3 and all(w.isdigit() for w in words[1:]):
            a, b = int(words[1]), int(words[2])
            settings = dict(self.settings, triggers=list(self.settings["triggers"]))
            if words[0] == "gate" and a < GATES:
                settings["triggers"][a] = b
                self.set_table(settings)
            elif words[0] == "range":
                settings["first"], settings["last"] = a, b
                self.set_table(settings)

    def _judge_empty_second(self, when: dt.datetime, peaks: list[str]) -> None:
        """Compares one empty-room second with the trigger table in effect at that second."""
        if not self.periods or self.periods[-1]["table"] != self._table:
            settings = self.settings
            self.periods.append({"table": self._table, "start": when, "end": when, "seconds": 0,
                                 "settings": dict(settings, triggers=list(settings["triggers"])) if settings else None,
                                 "flagged": []})
        period = self.periods[-1]
        period["end"] = when
        period["seconds"] += 1
        if period["settings"] is None:
            return
        triggers = period["settings"]["triggers"]
        for gate, value in enumerate(peaks):
            if value.isdigit() and int(value) > 0.75 * triggers[gate]:
                self.flagged.add(gate)
                if gate not in period["flagged"]:
                    period["flagged"].append(gate)

    def add(self, when: dt.datetime, row: dict) -> None:
        self.rows += 1
        self.received.append(when)
        self.first_seen = self.first_seen or when
        self.last_seen = when
        kind, fields = row["kind"], row["fields"]
        # A boot row, or uptime going backwards (the boot row itself may have been lost), is a restart.
        restarted = kind == "boot" or (self.previous_uptime is not None and row["uptime_ms"] < self.previous_uptime)
        self.previous_uptime = row["uptime_ms"]
        if restarted:
            self.previous_counter = None
            self.previous_stats = None
            self.previous_sec_when = None  # the next sec row starts a new running span
            if self.open is not None:
                self._close(when, ended_by="restart")
        elif self.previous_counter is not None:
            missing = (row["counter"] - self.previous_counter - 1) & 0xFFFF
            if missing:
                self.gaps += 1
                self.missing_rows += missing
        self.previous_counter = row["counter"]

        if kind == "sec":
            if (self.previous_sec_when is not None
                    and (when - self.previous_sec_when).total_seconds() <= LINK_GAP_S):
                self.spans[-1][1] = when
            else:
                self.spans.append([when, when])
            self.previous_sec_when = when
        elif kind == "link" and fields[0] == "lost":
            self.link_lost_rows += 1
        if kind == "sec":
            self.sec_rows += 1
            self.first_sec = self.first_sec or when
            self.last_sec = when
            if fields[0] == "0":
                for gate, value in enumerate(fields[2:]):
                    if value.isdigit():
                        current = self.empty_peaks[gate]
                        self.empty_peaks[gate] = int(value) if current is None else max(current, int(value))
                self._judge_empty_second(when, fields[2:])
        elif kind == "on":
            if self.open is not None:
                self._close(when, ended_by="new on")
            self.open = {"start": when, "end": None, "gate": _int(fields[0]), "energy": _int(fields[1]),
                         "note": ""}
        elif kind == "off":
            if self.open is None:
                self.open = {"start": self.first_seen, "end": None, "gate": None, "energy": None,
                             "note": "began before the data"}
            self._close(when)
        elif kind == "stats":
            # A pair is two consecutive stats rows with no restart between them (a restart clears
            # previous_stats above) and at most MAX_PAIR_UPTIME_MS apart in uptime, so a 16-bit
            # counter can have wrapped at most once in it. Rows further apart (a logger gap, lost
            # rows) make no pair and are counted. A pair keeps its receipt-time interval.
            values = {name: _int(value) for name, value in zip(STATS_NAMES, fields)}
            uptime = row["uptime_ms"]
            previous = self.previous_stats
            if (previous is not None
                    and all(values[name] is not None and previous[name] is not None for name in self.stats_deltas)):
                if 0 < uptime - self.previous_stats_uptime <= MAX_PAIR_UPTIME_MS:
                    deltas = {name: (values[name] - previous[name]) & 0xFFFF for name in self.stats_deltas}
                    self.stats_pair_list.append({"start": self.previous_stats_when, "end": when, "deltas": deltas})
                    for name in deltas:
                        self.stats_deltas[name] += deltas[name]
                else:
                    self.stats_skipped += 1
            self.previous_stats, self.previous_stats_uptime, self.previous_stats_when = values, uptime, when
            self.stats, self.stats_at = values, when

    def _close(self, when: dt.datetime, ended_by: str = "") -> None:
        interval, self.open = self.open, None
        interval["end"] = when
        if ended_by:
            interval["note"] = (interval["note"] + "; " if interval["note"] else "") + f"ended by {ended_by}"
        self.intervals.append(interval)

    def result(self) -> dict:
        intervals = list(self.intervals)
        if self.open is not None:
            intervals.append(dict(self.open, note=(self.open["note"] + "; " if self.open["note"] else "")
                                  + "still present at the end of the data"))
        present = sum(((i["end"] or self.last_seen) - i["start"]).total_seconds() for i in intervals)
        expected = ((self.last_sec - self.first_sec).total_seconds() + 1) if self.sec_rows else 0
        triggers = list(self.settings["triggers"]) if self.settings else None
        flags = [gate in self.flagged for gate in range(GATES)]
        return {"rows": self.rows, "first_seen": self.first_seen, "last_seen": self.last_seen,
                "sec_rows": self.sec_rows, "expected_seconds": expected, "intervals": intervals,
                "present_seconds": present, "empty_peaks": list(self.empty_peaks), "triggers": triggers,
                "settings": dict(self.settings) if self.settings else None, "flags": flags,
                "gaps": self.gaps, "missing_rows": self.missing_rows, "stats": self.stats,
                "stats_at": self.stats_at, "stats_deltas": dict(self.stats_deltas),
                "stats_pairs": len(self.stats_pair_list), "stats_pair_list": list(self.stats_pair_list),
                "stats_skipped": self.stats_skipped, "spans": [tuple(span) for span in self.spans],
                "running_s": sum((b - a).total_seconds() for a, b in self.spans),
                "received": list(self.received), "link_lost_rows": self.link_lost_rows,
                "periods": [{key: value for key, value in period.items() if key != "table"}
                            for period in self.periods]}


def _int(text: str) -> int | None:
    return int(text) if re.fullmatch(r"-?[0-9]{1,10}", text) else None


def link_outages(spans: list[tuple[dt.datetime, dt.datetime]], primary_rows: list[dt.datetime]) -> list[dict]:
    """Maximal down intervals inside each of the secondary's logged running spans. The link is up
    between two consecutively received primary rows at most LINK_GAP_S apart; it is down from a span's
    start to its first primary row, between rows further apart, and from the last primary row to the
    span's end, each when longer than LINK_GAP_S; a span with no primary row is down throughout if it
    is longer than LINK_GAP_S. Spans end wherever the secondary's own rows stopped arriving for more
    than LINK_GAP_S, so an outage never covers time that was not logged: one in progress there is
    cut, flagged at_end, and if the link is still down when logging resumes a new one starts, flagged
    at_start. An outage that prints as SHORT_OUTAGE_S or less is flagged short."""
    outages = []
    for first, last in spans:
        marks = [first] + sorted(when for when in primary_rows if first <= when <= last) + [last]
        for index, (begin, finish) in enumerate(zip(marks, marks[1:])):
            if (finish - begin).total_seconds() > LINK_GAP_S:
                seconds = (finish - begin).total_seconds()
                outages.append({"start": begin, "end": finish, "seconds": seconds,
                                "at_start": index == 0, "at_end": index == len(marks) - 2,
                                "short": round(seconds) <= SHORT_OUTAGE_S})
    return outages


def compute_summary(lines: Iterable[str], start: dt.datetime, end: dt.datetime) -> dict:
    """Per-unit summary of stored lines received in [start, end], read in time order. Each empty-room
    second is judged against the trigger table in effect at that row: the latest host row and later
    `set` rows of its unit, even if before start.

    Link outages come from positive evidence. The primary makes a sec row every second and its rows
    reach the logger only over the link, so within the secondary's logged running spans the link is
    up between two received primary rows at most LINK_GAP_S apart and down otherwise (see
    link_outages). Running spans are split wherever the secondary's own sec rows are more than
    LINK_GAP_S apart; time between them was not logged and is neither up nor down. The primary
    does not answer during a light sequence, so a long one (JP, about 5.5 s) reads as a short outage.

    Loss figures are loss while linked, over common time only: receipt time inside both a primary
    stats pair and a secondary stats pair (see _Unit.add for what makes a pair), after leaving out
    every pair that overlaps a link outage. A time when either board was off, restarting, out of
    contact with the logger or in an outage has no pair on that side and is left out instead of being
    counted as loss. Each pair's counter deltas are scaled by the fraction of its interval inside
    common time, and rates are counts per second of common time.
    poll loss = 1 - P.accepted rate / S.polls rate, answer loss = 1 - S.accepted rate / P.answers rate;
    None when common time is under MIN_LOSS_COVER_S or the rate divided by is zero. Nothing is
    clamped. The uncertainty is EDGE_UNCERTAINTY_S per separate stretch of common time, over it."""
    units = {"P": _Unit(), "S": _Unit()}
    rejected: int | None = None
    for stored_line in lines:
        stamp, _, rest = stored_line.rstrip("\r\n").partition(",")
        when = _parse_receipt(stamp)
        if when is None or when > end:
            continue
        if rest.startswith("H,"):
            parts = rest.split(",")
            if len(parts) == 22 and parts[1] in units and parts[2] == "triggers":
                settings = parse_trigger_reply(f"source={parts[3]}\nrange={parts[4]}-{parts[5]}\n"
                                               f"trigger_g0_to_g15={','.join(parts[6:])}\n")
                if settings is not None:
                    units[parts[1]].set_table(settings)
            elif len(parts) == 4 and parts[1:3] == ["-", "rejected"] and parts[3].isdigit() and when >= start:
                rejected = (rejected or 0) + int(parts[3])
            continue
        row = parse_log_line(rest)
        if row is None:
            continue
        unit = units[row["unit"]]
        if row["kind"] == "set":
            unit.apply_setting(row["fields"][0])
        if when >= start:
            unit.add(when, row)
    results = {name: unit.result() for name, unit in units.items()}
    primary, secondary = results["P"], results["S"]
    def overlap(a: dict, b: dict) -> float:
        return max(0.0, (min(a["end"], b["end"]) - max(a["start"], b["start"])).total_seconds())

    # A pair that overlaps a link outage holds the outage's missing traffic unevenly, which scaling
    # cannot remove, so such pairs are left out whole: the figures are loss while linked.
    outages = link_outages(secondary["spans"], primary["received"])
    p_pairs, s_pairs = ([pair for pair in unit["stats_pair_list"] if not any(overlap(pair, o) > 0 for o in outages)]
                        for unit in (primary, secondary))

    # Each unit's pairs are consecutive and do not overlap one another, so the overlaps of every
    # primary pair with every secondary pair are disjoint and their sum is the common time.
    common = sum(overlap(a, b) for a in p_pairs for b in s_pairs)
    # Separate common stretches: maximal runs of contiguous or overlapping common time. At each edge of
    # a stretch a pair's traffic is not spread evenly over it (a board stopping or a row arriving late),
    # which the scaling cannot see; EDGE_UNCERTAINTY_S per stretch bounds that.
    pieces = sorted((max(a["start"], b["start"]), min(a["end"], b["end"])) for a in p_pairs for b in s_pairs
                    if overlap(a, b) > 0)
    stretches = 0
    reach: dt.datetime | None = None
    for begin, finish in pieces:
        if reach is None or begin > reach:
            stretches += 1
        reach = finish if reach is None else max(reach, finish)
    uncertainty = EDGE_UNCERTAINTY_S * stretches / common if common else None

    def rate(pairs: list[dict], others: list[dict], name: str) -> float:
        count = 0.0
        for pair in pairs:
            length = (pair["end"] - pair["start"]).total_seconds()
            if length > 0:
                count += pair["deltas"][name] * sum(overlap(pair, other) for other in others) / length
        return count / common

    def loss(received: float, sent: float) -> float | None:
        return 1 - received / sent if sent else None

    poll_loss = answer_loss = None
    if common >= MIN_LOSS_COVER_S:
        poll_loss = loss(rate(p_pairs, s_pairs, "accepted"), rate(s_pairs, p_pairs, "polls"))
        answer_loss = loss(rate(s_pairs, p_pairs, "accepted"), rate(p_pairs, s_pairs, "answers"))
    down = sum(outage["seconds"] for outage in outages)
    short = [outage for outage in outages if outage["short"]]
    return {"start": start, "end": end, "units": results, "rejected": rejected, "common_s": common,
            "stretches": stretches, "uncertainty": uncertainty, "poll_loss": poll_loss, "answer_loss": answer_loss,
            "outages": outages, "down_s": down, "running_s": secondary["running_s"],
            "short_outages": len(short), "short_s": sum(outage["seconds"] for outage in short),
            "link_lost_rows": secondary["link_lost_rows"],
            "down_fraction": down / secondary["running_s"] if secondary["running_s"] else None}


def _clock(when: dt.datetime | None) -> str:
    return when.strftime("%Y-%m-%d %H:%M:%S") if when else "?"


def _duration(seconds: float) -> str:
    seconds = int(round(seconds))
    return f"{seconds // 3600}h{seconds % 3600 // 60:02d}m{seconds % 60:02d}s"


def format_summary(summary: dict, hours: float) -> str:
    out = [f"Link log summary for the last {hours:g} h "
           f"({_clock(summary['start'])} to {_clock(summary['end'])} UTC)"]
    rejected = summary["rejected"]
    out.append(f"Rejected lines: {rejected if rejected is not None else 'not recorded'}")
    for name, title in (("P", "primary"), ("S", "secondary")):
        unit = summary["units"][name]
        out.append("")
        out.append(f"Unit {name} ({title})")
        if not unit["rows"]:
            out.append("  no rows")
            continue
        if unit["sec_rows"]:
            fraction = min(1.0, unit["sec_rows"] / unit["expected_seconds"])
            out.append(f"  sec rows: {unit['sec_rows']} of {unit['expected_seconds']:.0f} seconds between the "
                       f"first and last ({fraction:.1%})")
        else:
            out.append("  sec rows: 0")
        out.append(f"  row gaps: {unit['gaps']} ({unit['missing_rows']} rows missing)")
        out.append(f"  presence: {len(unit['intervals'])} intervals, {_duration(unit['present_seconds'])} in total")
        for interval in unit["intervals"]:
            end = interval["end"] or unit["last_seen"]
            trigger = (f"gate {interval['gate']} energy {interval['energy']}" if interval["gate"] is not None
                       else "trigger not seen")
            note = f" ({interval['note']})" if interval["note"] else ""
            out.append(f"    {_clock(interval['start'])} to {_clock(end)}  "
                       f"{_duration((end - interval['start']).total_seconds())}  {trigger}{note}")
        settings = unit["settings"]
        if settings:
            out.append(f"  empty-room peaks (seconds with present=0) beside the latest triggers "
                       f"(source {settings['source']}, range {settings['first']}-{settings['last']}); "
                       f"ABOVE 75% judges each second by the table in effect then:")
        else:
            out.append("  empty-room peaks (seconds with present=0) beside the latest triggers (triggers unknown); "
                       "ABOVE 75% judges each second by the table in effect then:")
        out.append("    gate   peak  trigger  ratio")
        for gate in range(GATES):
            peak = unit["empty_peaks"][gate]
            trigger = unit["triggers"][gate] if unit["triggers"] else None
            ratio = f"{peak / trigger:.0%}" if peak is not None and trigger else "?"
            flag = "  ABOVE 75%" if unit["flags"][gate] else ""
            outside = ("  (outside range)" if settings and not settings["first"] <= gate <= settings["last"]
                       else "")
            out.append(f"    {gate:4d} {peak if peak is not None else '-':>6} "
                       f"{trigger if trigger is not None else '?':>8} {ratio:>6}{flag}{outside}")
        if unit["periods"]:
            out.append("  trigger tables in effect for the empty-room seconds:")
        for period in unit["periods"]:
            span = (f"    {_clock(period['start'])} to {_clock(period['end'])}  "
                    f"{period['seconds']} s")
            table = period["settings"]
            if table is None:
                out.append(f"{span}  table unknown: ?")
                continue
            flagged = ", ".join(str(gate) for gate in sorted(period["flagged"])) or "none"
            out.append(f"{span}  source {table['source']}, range {table['first']}-{table['last']}: "
                       f"gates above 75%: {flagged}")
        if unit["stats"]:
            values = " ".join(f"{key}={value}" for key, value in unit["stats"].items())
            out.append(f"  link stats at {_clock(unit['stats_at'])}: {values}")
        else:
            out.append("  link stats: none")
        out.append(f"  stats pairs skipped: {unit['stats_skipped']} (consecutive rows more than "
                   f"{MAX_PAIR_UPTIME_MS // 1000} s apart in uptime)")
    out.append("")
    running, down, outages = summary["running_s"], summary["down_s"], summary["outages"]
    share = f"{summary['down_fraction']:.1%}" if summary["down_fraction"] is not None else "n/a"
    out.append(f"link down: {len(outages)} outage(s), {down:.0f} s of {running:.0f} s logged ({share}), judged by "
               f"whether the primary's rows were arriving (none for over {LINK_GAP_S} s while the secondary was "
               "logged counts as down)")
    out.append(f"  of which short ({SHORT_OUTAGE_S} s or less): {summary['short_outages']}, "
               f"{summary['short_s']:.0f} s (possibly light sequences, during which the primary does not answer)")
    for outage in sorted(outages, key=lambda o: o["seconds"], reverse=True)[:OUTAGES_LISTED]:
        edges = [text for flag, text in ((outage["at_start"], "at the start of the logged time"),
                                         (outage["at_end"], "still down at the end of the logged time"),
                                         (outage["short"], SHORT_HINT)) if flag]
        note = f"  ({'; '.join(edges)})" if edges else ""
        out.append(f"  from {_clock(outage['start'])}  {outage['seconds']:.0f} s{note}")
    out.append(f"  `link lost` rows from the secondary: {summary['link_lost_rows']} (a cross-check; not used above)")
    if summary["down_fraction"] is not None and summary["down_fraction"] > 0.01:
        out.append(f"NOTE: the link was down for {share} of the secondary's logged running time; the loss figures "
                   "below leave that time out.")
    out.append("")
    out.append("Link loss over common time: receipt time covered by both a primary and a secondary pair of "
               "consecutive stats rows (no restart between them, at most "
               f"{MAX_PAIR_UPTIME_MS // 1000} s apart, not overlapping a link outage). Each pair's counts are "
               "scaled by its share inside "
               "common time. The uncertainty allows "
               f"{EDGE_UNCERTAINTY_S} s of traffic at the edges of each separate stretch of common time. n/a under "
               f"{MIN_LOSS_COVER_S // 60} minutes of common time or with nothing to divide by; a figure below "
               f"{INCONSISTENT_BELOW:.0%} or above 100% is marked inconsistent.")
    out.append(f"  common time: {summary['common_s']:.0f} s in {summary['stretches']} stretch(es)")
    uncertainty = summary["uncertainty"]
    margin = f" (+/- {math.ceil(uncertainty * 1000 - 1e-9) / 10:.1f}%)" if uncertainty is not None else ""
    for key, name, text in (("poll_loss", "poll loss while linked",
                             "polls the secondary built that the primary did not accept"),
                            ("answer_loss", "answer loss while linked",
                             "answers the primary handed to its radio that the secondary did not accept")):
        loss = summary[key]
        if loss is not None:
            figure = f"{loss:.1%}{margin}"
            if loss < INCONSISTENT_BELOW or loss > 1:
                figure += "  inconsistent"
        elif summary["common_s"] < MIN_LOSS_COVER_S:
            figure = f"n/a (needs {MIN_LOSS_COVER_S // 60} minutes of common time, have {summary['common_s']:.0f} s)"
        else:
            figure = "n/a (nothing to divide by)"
        out.append(f"  {name} ({text}): {figure}")
    out.append("  These exclude time the link was down or a board was off; see link down above for outages.")
    return "\n".join(out) + "\n"


def _lock(directory: Path):
    directory.mkdir(parents=True, exist_ok=True)
    lock = (directory / LOCK_NAME).open("a")
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        lock.close()
        return None
    return lock


def run_log(args) -> int:
    lock = _lock(LINK)
    if lock is None:
        raise ValueError("A logger is already running for this workspace")
    with lock:
        named = args.port or os.environ.get("GARAGE_LINK_PORT")
        first = choose_port(args.port, os.environ)  # an unusable choice ends here, before recording

        def open_port():
            # Without a named port, choose again on each reopen in case the device was renumbered.
            return SerialPort(named or choose_port(None, {}))

        socket_path = LINK / SOCKET_NAME
        socket_path.unlink(missing_ok=True)
        requests: queue.Queue = queue.Queue()
        server = ControlServer(socket_path, requests)
        logger = Logger(LINK, open_port, requests=requests)
        print(f"Recording {first} to {LINK}. Stop with Control-C.", flush=True)
        try:
            while True:
                logger.step()
        finally:
            server.close()
            logger.close()
    return 0


def run_send(args) -> int:
    text = validate_command(args.command)
    lock = _lock(LINK)
    if lock is None:
        status, reply = send_via_socket(LINK / SOCKET_NAME, text)
    else:
        with lock:
            port = SerialPort(choose_port(args.port, os.environ))
            try:
                status, reply = exchange(port, text)
            finally:
                port.close()
    if status != "ok":
        print(reply.rstrip("\n"), file=sys.stderr)
        return 1
    sys.stdout.write(reply)
    return 1 if reply.startswith("error") else 0


def run_summary(args) -> int:
    if args.hours <= 0:
        raise ValueError("--hours must be positive")
    end = utc_now()
    start = end - dt.timedelta(hours=args.hours)
    files = sorted(path for path in LINK.glob("*.csv") if HOURLY.fullmatch(path.name)) if LINK.exists() else []

    def lines():
        for path in files:
            with path.open(encoding="ascii", errors="replace") as source:
                yield from source

    sys.stdout.write(format_summary(compute_summary(lines(), start, end), args.hours))
    return 0


def main() -> None:
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(required=True)
    log = sub.add_parser("log", help="record the secondary's log lines")
    log.add_argument("--port", help="serial device (default: GARAGE_LINK_PORT or the only /dev/cu.usbmodem*)")
    log.set_defaults(run=run_log)
    send = sub.add_parser("send", help="send one console line and print its reply")
    send.add_argument("command", help='the console line, quoted, for example "p status"')
    send.add_argument("--port", help="serial device, used only when no logger is running")
    send.set_defaults(run=run_send)
    summary = sub.add_parser("summary", help="summarise the recorded log")
    summary.add_argument("--hours", type=float, default=24, help="hours to cover (default 24)")
    summary.set_defaults(run=run_summary)
    args = parser.parse_args()
    try:
        code = args.run(args)
    except (ValueError, OSError) as error:
        parser.exit(1, f"{error}\n")
    except KeyboardInterrupt:
        parser.exit(130, "\n")
    parser.exit(code)


if __name__ == "__main__":
    main()
