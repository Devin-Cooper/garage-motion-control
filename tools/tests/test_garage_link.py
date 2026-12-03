from __future__ import annotations

import datetime as dt
from collections import deque
import re
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import garage_link as gl  # noqa: E402

UTC = dt.timezone.utc

FIRMWARE_SEC = ("L,S,41,123456,sec,1,10,65535,30000,3000,2000,500,400,401,300,299,0,1,250,250,200,7,12345"
                "*7150")
FIRMWARE_LIGHT = "L,P,42,4294967295,light,shutting-down-then-jp,lockout-wait,BypassToExtended*9851"
README_OFF = "L,S,5,1234,off*9E52"


def signed(body: str) -> str:
    """A log line with its check, computed by the code under test."""
    return f"{body}*{gl.crc16_kermit(body.encode('utf-8')):04X}"


def framed_end(number: int, text: str) -> str:
    data = text.encode("ascii")
    return f"R,{number},end,{len(data)},{gl.crc16_kermit(data):04X}"


def feed_all(collector: gl.ReplyCollector, lines: list[str]):
    results = [collector.feed(line) for line in lines]
    return [result for result in results if result is not None]


class FakeClock:
    def __init__(self, start: float = 1000.0):
        self.now = start

    def __call__(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        self.now += max(seconds, 0.0)


class WallClock:
    """A UTC clock that advances by a fixed step on each call."""

    def __init__(self, start: dt.datetime, step: dt.timedelta = dt.timedelta(0)):
        self.now = start
        self.step = step

    def __call__(self) -> dt.datetime:
        value = self.now
        self.now += self.step
        return value


def use_test_tags(case: unittest.TestCase) -> None:
    """Known tags (tq1, tq2, ...) for one test; the module's tag source is restored afterwards."""
    case.addCleanup(setattr, gl, "TAGS", gl.TAGS)
    gl.TAGS = gl.TagSource("tq")


class FakePort:
    """Returns scripted chunks from read(); an exception in the script is raised instead."""

    def __init__(self, script: list):
        self.script = list(script)
        self.written = b""
        self.closed = False

    def read(self, n: int) -> bytes:
        if not self.script:
            return b""
        item = self.script.pop(0)
        if isinstance(item, BaseException):
            raise item
        return item

    def write(self, data: bytes) -> None:
        self.written += data

    def close(self) -> None:
        self.closed = True


class TimedPort(FakePort):
    """A fake port whose every read takes 0.3 s of fake time; records when the first write came."""

    def __init__(self, script: list):
        super().__init__(script)
        self.clock = FakeClock()
        self.reads = 0
        self.reads_before_write = None

    def read(self, n: int) -> bytes:
        self.clock.now += 0.3
        self.reads += 1
        return super().read(n)

    def write(self, data: bytes) -> None:
        if self.reads_before_write is None:
            self.reads_before_write = self.reads
        super().write(data)


class CrcAndParseTests(unittest.TestCase):
    def test_crc_matches_firmware(self):
        for line in (FIRMWARE_SEC, FIRMWARE_LIGHT, README_OFF):
            self.assertIsNotNone(gl.parse_log_line(line), line)
        row = gl.parse_log_line(FIRMWARE_SEC)
        self.assertEqual(row["unit"], "S")
        self.assertEqual(row["counter"], 41)
        self.assertEqual(row["uptime_ms"], 123456)
        self.assertEqual(row["kind"], "sec")
        self.assertEqual(len(row["fields"]), 18)
        self.assertEqual(row["fields"][:3], ["1", "10", "65535"])
        light = gl.parse_log_line(FIRMWARE_LIGHT)
        self.assertEqual(light["uptime_ms"], 4294967295)
        self.assertEqual(light["fields"], ["shutting-down-then-jp", "lockout-wait", "BypassToExtended"])
        self.assertEqual(gl.crc16_kermit(b"123456789"), 0x2189)

    def test_bad_check_rejected(self):
        self.assertIsNone(gl.parse_log_line(README_OFF[:-1] + "3"))
        self.assertIsNone(gl.parse_log_line(README_OFF.replace("1234", "1235")))
        self.assertIsNone(gl.parse_log_line("L,S,5,1234,off*9e52"))  # lowercase hex
        self.assertIsNone(gl.parse_log_line("L,S,5,1234,off*9E5"))
        self.assertIsNone(gl.parse_log_line("L,S,5,1234,off*9E522"))
        self.assertIsNone(gl.parse_log_line("L,S,5,1234,off"))
        self.assertIsNone(gl.parse_log_line(""))

    def test_wrong_field_count_rejected(self):
        self.assertIsNone(gl.parse_log_line(signed("L,S,5,1234,off,1")))
        self.assertIsNone(gl.parse_log_line(signed("L,S,5,1234,on,3")))
        self.assertIsNone(gl.parse_log_line(signed("L,S,5,1234,on,3,4,5")))
        self.assertIsNone(gl.parse_log_line(signed(FIRMWARE_SEC.split("*")[0] + ",9")))
        self.assertIsNotNone(gl.parse_log_line(signed("L,S,5,1234,on,3,400")))
        expected = {"sec": 18, "on": 2, "off": 0, "radar": 1, "light": 3, "link": 1, "set": 1,
                    "stats": 13, "boot": 3}
        self.assertEqual(gl.FIELD_COUNTS, expected)

    def test_unknown_kind_rejected(self):
        self.assertIsNone(gl.parse_log_line(signed("L,S,5,1234,offf")))
        self.assertIsNone(gl.parse_log_line(signed("L,X,5,1234,off")))
        self.assertIsNone(gl.parse_log_line(signed("L,S,5x,1234,off")))
        self.assertIsNone(gl.parse_log_line(signed("L,S,5,-1234,off")))
        self.assertIsNone(gl.parse_log_line(signed("R,S,5,1234,off")))
        self.assertIsNone(gl.parse_log_line(signed("L,S,5,1234,set,café")))
        self.assertIsNone(gl.parse_log_line(signed("L,S,5,1234,set,tab\there")))

    def test_counter_and_uptime_ranges(self):
        self.assertIsNotNone(gl.parse_log_line(signed("L,S,65535,4294967295,off")))
        self.assertIsNone(gl.parse_log_line(signed("L,S,65536,1234,off")))
        self.assertIsNone(gl.parse_log_line(signed("L,S,5,4294967296,off")))


class LineReaderTests(unittest.TestCase):
    def test_port_vanishes_mid_line(self):
        reader = gl.LineReader()
        self.assertEqual(reader.feed(b"L,S,5,12"), [])
        reader.reset()
        self.assertEqual(reader.feed(README_OFF.encode() + b"\r\n"), [README_OFF])

    def test_line_reader_splits_and_strips(self):
        reader = gl.LineReader()
        self.assertEqual(reader.feed(b"a\r\nb"), ["a"])
        self.assertEqual(reader.feed(b"c\n\n"), ["bc", ""])

    def test_line_reader_caps_long_line(self):
        reader = gl.LineReader(max_line=512)
        self.assertEqual(reader.feed(b"x" * 300), [])
        self.assertEqual(reader.feed(b"x" * 300), [])
        self.assertEqual(reader.feed(b"y" * 100 + b"\nok\n"), ["ok"])
        self.assertEqual(reader.overlong, 1)
        self.assertEqual(reader.feed(b"z" * 600 + b"\nfine\n"), ["fine"])
        self.assertEqual(reader.overlong, 2)
        self.assertEqual(reader.feed(b"w" * 512 + b"\n"), ["w" * 512])
        self.assertEqual(reader.overlong, 2)

    def test_line_reader_caps_partial_line_at_once(self):
        reader = gl.LineReader(max_line=512)
        self.assertEqual(reader.feed(b"x" * 600), [])
        self.assertEqual(reader.overlong, 1)  # counted before its newline arrives
        self.assertEqual(reader.feed(b"x" * 600), [])
        self.assertEqual(reader.overlong, 1)
        self.assertEqual(reader.feed(b"tail\nok\n"), ["ok"])
        self.assertEqual(reader.overlong, 1)

    def test_line_reader_reset_ends_discard(self):
        reader = gl.LineReader(max_line=512)
        self.assertEqual(reader.feed(b"x" * 600), [])
        reader.reset()  # the port went away in the middle of the overlong line
        self.assertEqual(reader.feed(b"good\n"), ["good"])

    def test_line_reader_bad_bytes_rejected_by_parser(self):
        reader = gl.LineReader()
        damaged = README_OFF.encode().replace(b"off", b"o\xe6f")
        [line] = reader.feed(damaged + b"\n")
        self.assertIn("�", line)
        self.assertIsNone(gl.parse_log_line(line))


class HourlyWriterAndPruneTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.directory = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def test_hourly_rollover(self):
        times = iter([dt.datetime(2026, 12, 3, 9, 59, 59, 999000, tzinfo=UTC),
                      dt.datetime(2026, 12, 3, 10, 0, 0, 1000, tzinfo=UTC)])
        writer = gl.HourlyWriter(self.directory, clock=lambda: next(times))
        writer.write(README_OFF)
        writer.write(FIRMWARE_LIGHT)
        writer.close()
        first = (self.directory / "2026-12-03T09.csv").read_text()
        second = (self.directory / "2026-12-03T10.csv").read_text()
        self.assertEqual(first, "2026-12-03T09:59:59.999Z," + README_OFF + "\n")
        self.assertEqual(second, "2026-12-03T10:00:00.001Z," + FIRMWARE_LIGHT + "\n")

    def test_hourly_rollover_hooks(self):
        times = iter([dt.datetime(2026, 12, 3, 9, 30, tzinfo=UTC),
                      dt.datetime(2026, 12, 3, 10, 0, 5, tzinfo=UTC)])
        seen = []
        writer = gl.HourlyWriter(self.directory, clock=lambda: next(times),
                                 before_rollover=lambda: ["H,-,rejected,3"],
                                 after_rollover=seen.append)
        writer.write(README_OFF)
        writer.write(README_OFF)
        writer.close()
        first = (self.directory / "2026-12-03T09.csv").read_text().splitlines()
        self.assertEqual(first[1], "2026-12-03T10:00:05.000Z,H,-,rejected,3")
        self.assertEqual(seen, [dt.datetime(2026, 12, 3, 10, 0, 5, tzinfo=UTC)])

    def make(self, name: str) -> Path:
        path = self.directory / name
        path.write_text("x\n")
        return path

    def test_prune_keeps_48_hours(self):
        now = dt.datetime(2026, 12, 3, 12, 0, tzinfo=UTC)
        h47 = self.make("2026-12-01T13.csv")
        h48 = self.make("2026-12-01T12.csv")
        h49 = self.make("2026-12-01T11.csv")
        note = self.make("notes.txt")
        deleted = gl.prune(self.directory, now)
        self.assertEqual(deleted, [h49])
        self.assertTrue(h47.exists() and h48.exists() and note.exists())
        self.assertFalse(h49.exists())
        # Later in the same hour the 48-hour file is still kept.
        self.assertEqual(gl.prune(self.directory, now + dt.timedelta(minutes=59)), [])

    def test_prune_ignores_other_files(self):
        now = dt.datetime(2026, 12, 3, 12, 0, tzinfo=UTC)
        others = [self.make(name) for name in (
            "lock", "control.sock", "2020-01-01T00.csv.bak", "2020-01-01T00.txt", "2020-01-01.csv",
            "x2020-01-01T00.csv", "2020-13-01T00.csv")]
        (self.directory / "2020-01-01T01.csv").mkdir()
        old = self.make("2020-01-01T00.csv")
        self.assertEqual(gl.prune(self.directory, now), [old])
        for path in others:
            self.assertTrue(path.exists(), path)
        self.assertTrue((self.directory / "2020-01-01T01.csv").is_dir())


class ReplyCollectorTests(unittest.TestCase):
    def test_reply_complete(self):
        text = "state=off deadline_ms=0\nframes=3\n"
        collector = gl.ReplyCollector()
        results = feed_all(collector, ["R,4,begin", "state=off deadline_ms=0", "frames=3", framed_end(4, text)])
        self.assertEqual(results, [("ok", text)])
        self.assertFalse(collector.is_open)

    def test_reply_empty(self):
        collector = gl.ReplyCollector()
        self.assertEqual(feed_all(collector, ["R,1,begin", "R,1,end,0,0000"]), [("ok", "")])

    def test_reply_count_mismatch_is_error(self):
        text = "detect ok\n"
        end = framed_end(2, text)
        number, _, length, crc = end.split(",")[1:]
        bad = f"R,{number},end,{int(length) + 1},{crc}"
        results = feed_all(gl.ReplyCollector(), ["R,2,begin", "detect ok", bad])
        self.assertEqual(results, [("error", "reply damaged in transit")])

    def test_reply_crc_mismatch_is_error(self):
        text = "detect ok\n"
        end = framed_end(2, text)
        crc = int(end.rsplit(",", 1)[1], 16) ^ 0x0001
        bad = end.rsplit(",", 1)[0] + f",{crc:04X}"
        results = feed_all(gl.ReplyCollector(), ["R,2,begin", "detect ok", bad])
        self.assertEqual(results, [("error", "reply damaged in transit")])
        # A line changed in transit with the right length is caught by the CRC.
        results = feed_all(gl.ReplyCollector(), ["R,2,begin", "detect ko", end])
        self.assertEqual(results, [("error", "reply damaged in transit")])

    def test_reply_error_line(self):
        collector = gl.ReplyCollector()
        self.assertEqual(collector.feed("R,7,error,error no reply from primary"),
                         ("error", "error no reply from primary"))
        self.assertFalse(collector.is_open)

    def test_port_vanishes_mid_reply(self):
        collector = gl.ReplyCollector()
        self.assertIsNone(collector.abort())
        feed_all(collector, ["R,9,begin", "state=off"])
        self.assertEqual(collector.abort(), ("error", "port lost during reply"))
        self.assertIsNone(collector.abort())

    def test_reply_escape_undone(self):
        original = "R,1,end,0,0000\n L,x\n"
        collector = gl.ReplyCollector()
        results = feed_all(collector, ["R,3,begin", " R,1,end,0,0000", "  L,x", framed_end(3, original)])
        self.assertEqual(results, [("ok", original)])

    def test_log_line_inside_reply_goes_to_log(self):
        text = "a\nb\n"
        collector = gl.ReplyCollector()
        self.assertTrue(collector.claims("R,5,begin"))
        collector.feed("R,5,begin")
        self.assertTrue(collector.claims("a"))
        collector.feed("a")
        self.assertFalse(collector.claims(README_OFF))
        self.assertIsNone(collector.feed(README_OFF))
        collector.feed("b")
        self.assertEqual(collector.feed(framed_end(5, text)), ("ok", text))

        # Through the logger: the log line inside the reply is stored, the reply is whole.
        with tempfile.TemporaryDirectory() as name:
            wall = WallClock(dt.datetime(2026, 12, 3, 9, 0, tzinfo=UTC))
            use_test_tags(self)
            port = FakePort([("R,5,sent,tq1\nR,5,begin\na\n" + README_OFF + "\nb\n" + framed_end(5, text) + "\n").encode()])
            clock = FakeClock()
            logger = gl.Logger(Path(name), lambda: port, clock=clock, sleep=clock.sleep, wallclock=wall,
                               query_on_open=False, out=_Sink(), discard_seconds=0)
            self.addCleanup(logger.writer.close)
            done = []
            logger.submit("p status", lambda status, reply: done.append((status, reply)))
            for _ in range(3):
                logger.step()
            self.assertEqual(done, [("ok", text)])
            stored = (Path(name) / "2026-12-03T09.csv").read_text().splitlines()
            self.assertEqual(stored, ["2026-12-03T09:00:00.000Z," + README_OFF])

    def test_reply_begin_interrupts_open_reply(self):
        text = "x\n"
        collector = gl.ReplyCollector()
        self.assertEqual(feed_all(collector, ["R,1,begin", "partial", "R,2,begin"]),
                         [("error", "reply interrupted")])
        self.assertTrue(collector.is_open)
        self.assertEqual(feed_all(collector, ["x", framed_end(2, text)]), [("ok", text)])

    def test_reply_end_number_mismatch(self):
        text = "x\n"
        collector = gl.ReplyCollector()
        results = feed_all(collector, ["R,1,begin", "x", framed_end(2, text)])
        self.assertEqual(len(results), 1)
        self.assertEqual(results[0][0], "error")
        self.assertFalse(collector.is_open)

    def test_reply_with_bad_bytes_is_damaged(self):
        text = "a\n"
        results = feed_all(gl.ReplyCollector(), ["R,1,begin", "�", framed_end(1, text)])
        self.assertEqual(results, [("error", "reply damaged in transit")])


class TriggerReplyTests(unittest.TestCase):
    GOOD = ("source=saved\nrange=1-12\n"
            "trigger_g0_to_g15=900,800,700,600,500,400,300,200,100,110,120,130,140,150,160,170\n"
            "saved_record=ok\n")

    def test_trigger_reply_parsed(self):
        parsed = gl.parse_trigger_reply(self.GOOD)
        self.assertEqual(parsed, {"source": "saved", "first": 1, "last": 12,
                                  "triggers": [900, 800, 700, 600, 500, 400, 300, 200, 100, 110, 120, 130,
                                               140, 150, 160, 170]})
        # Unrelated console lines among the reply are ignored.
        self.assertEqual(gl.parse_trigger_reply("link up\n" + self.GOOD), parsed)
        row = gl.trigger_host_row("P", parsed)
        self.assertEqual(row, "H,P,triggers,saved,1,12,900,800,700,600,500,400,300,200,100,110,120,130,140,"
                              "150,160,170")
        self.assertEqual(len(row.split(",")) - 1, 21)

    def test_trigger_reply_malformed_gives_none(self):
        bad = [
            "",
            self.GOOD.replace("source=saved\n", ""),
            self.GOOD.replace("source=saved", "source=flash"),
            self.GOOD.replace("range=1-12", "range=12-1"),
            self.GOOD.replace("range=1-12", "range=1-16"),
            self.GOOD.replace("range=1-12", "range=1"),
            self.GOOD.replace(",170\n", "\n"),
            self.GOOD.replace(",170\n", ",170,1\n"),
            self.GOOD.replace("900", "0"),
            self.GOOD.replace("900", "65536"),
            self.GOOD.replace("900", "9x0"),
            self.GOOD + "range=1-12\n",
            "error primary command in progress\n",
        ]
        for text in bad:
            self.assertIsNone(gl.parse_trigger_reply(text), text)


def stored(when: dt.datetime, line: str) -> str:
    return when.strftime("%Y-%m-%dT%H:%M:%S.") + f"{when.microsecond // 1000:03d}Z," + line


class SummaryTests(unittest.TestCase):
    START = dt.datetime(2026, 12, 3, 9, 0, tzinfo=UTC)

    def at(self, seconds: float) -> dt.datetime:
        return self.START + dt.timedelta(seconds=seconds)

    def sec(self, unit: str, counter: int, present: int, peaks: list[int]) -> str:
        return signed(f"L,{unit},{counter},{counter * 1000},sec,{present},10," + ",".join(map(str, peaks)))

    def run_summary(self, lines: list[str]):
        return gl.compute_summary(lines, self.START - dt.timedelta(hours=1), self.at(3600))

    def test_summary_gaps_boot_and_wrap(self):
        rows = [signed(f"L,S,{c},{c},off") for c in (10, 11)]
        rows += [signed("L,S,0,5,boot,secondary,0000ABCD,defaults")]
        rows += [signed(f"L,S,{c},{c},off") for c in (1, 2, 65534, 65535, 0, 1, 5, 6)]
        rows += [signed(f"L,P,{c},{c},off") for c in (100, 101)]
        lines = [stored(self.at(i), row) for i, row in enumerate(rows)]
        result = self.run_summary(lines)
        # 2 -> 65534 is a real jump of 65531 missing rows; 1 -> 5 misses 3.
        self.assertEqual(result["units"]["S"]["gaps"], 2)
        self.assertEqual(result["units"]["S"]["missing_rows"], 65531 + 3)
        self.assertEqual(result["units"]["P"]["gaps"], 0)

        simple = [signed(f"L,S,{c},{c},off") for c in (65534, 65535, 0, 1, 4)]
        result = self.run_summary([stored(self.at(i), row) for i, row in enumerate(simple)])
        self.assertEqual((result["units"]["S"]["gaps"], result["units"]["S"]["missing_rows"]), (1, 2))

        # A restart whose boot row was lost: uptime goes backwards, so the counter restart is no gap.
        lost_boot = [signed(f"L,P,{c},{u},off") for c, u in ((500, 90000), (501, 91000), (0, 40), (1, 1040))]
        result = self.run_summary([stored(self.at(i), row) for i, row in enumerate(lost_boot)])
        self.assertEqual((result["units"]["P"]["gaps"], result["units"]["P"]["missing_rows"]), (0, 0))

    def test_summary_counter_wrap_with_rising_uptime(self):
        rows = [signed(f"L,S,{c},{1000 + i},off") for i, c in enumerate((65532, 65533, 1, 2))]
        result = self.run_summary([stored(self.at(i), row) for i, row in enumerate(rows)])
        # 65534, 65535 and 0 are missing: one gap of three rows.
        self.assertEqual((result["units"]["S"]["gaps"], result["units"]["S"]["missing_rows"]), (1, 3))
        # Uptime keeps rising (no restart), so only the counter's own wrap is in play.
        rows = [signed(f"L,S,{c},{1000 + i},off") for i, c in enumerate((65534, 65535, 0, 1))]
        result = self.run_summary([stored(self.at(i), row) for i, row in enumerate(rows)])
        self.assertEqual((result["units"]["S"]["gaps"], result["units"]["S"]["missing_rows"]), (0, 0))

    def test_summary_restart_without_boot_row(self):
        rows = [signed("L,P,10,60000,stats,100,60000,0,0,0,0,0,0,-60,0,0,0,0"),
                signed("L,P,11,120000,stats,700,60600,0,0,0,0,0,0,-60,0,0,0,0"),
                signed("L,P,0,30,off"),  # restarted; its boot row never arrived
                signed("L,P,1,60030,stats,600,500,0,0,0,0,0,0,-61,0,0,0,0"),
                signed("L,P,2,120030,stats,1200,1100,0,0,0,0,0,0,-61,0,0,0,0"),
                signed("L,S,1,60000,stats,0,0,0,0,0,0,0,0,-60,0,0,0,0"),
                signed("L,S,2,120000,stats,575,0,0,0,0,0,0,0,-60,0,0,0,0"),
                signed("L,S,3,180000,stats,1150,0,0,0,0,0,0,0,-60,0,0,0,0")]
        result = self.run_summary([stored(self.at(i), row) for i, row in enumerate(rows)])
        unit = result["units"]["P"]
        self.assertEqual((unit["gaps"], unit["missing_rows"]), (0, 0))
        self.assertEqual(unit["stats_deltas"]["answers"], 600 + 600)  # not 65536 - 60600 + 1100
        # The uptime-backwards restart starts afresh: no pair across it, and none skipped either.
        self.assertEqual((unit["stats_pairs"], unit["stats_skipped"]), (2, 0))

    def test_summary_empty_room_peaks(self):
        quiet = [0] * 16
        quiet[3] = 100
        quiet[4] = 50
        busy = [900] * 16
        triggers = [1000] * 16
        triggers[3] = 120
        host = "H,S,triggers,saved,0,15," + ",".join(map(str, triggers))
        lines = [stored(self.at(0), host),
                 stored(self.at(1), self.sec("S", 1, 0, quiet)),
                 stored(self.at(2), self.sec("S", 2, 1, busy)),
                 stored(self.at(3), self.sec("S", 3, 0, quiet))]
        unit = self.run_summary(lines)["units"]["S"]
        self.assertEqual(unit["empty_peaks"][3], 100)
        self.assertEqual(unit["empty_peaks"][4], 50)
        self.assertEqual(unit["empty_peaks"][0], 0)
        self.assertEqual(unit["triggers"][3], 120)
        self.assertTrue(unit["flags"][3])        # 100 > 0.75 * 120
        self.assertFalse(unit["flags"][4])
        self.assertEqual(unit["sec_rows"], 3)
        text = gl.format_summary(self.run_summary(lines), 1)
        self.assertIn("ABOVE 75%", text)

        # No host row: triggers unknown, nothing flagged, shown as '?'.
        unit = self.run_summary(lines[1:])["units"]["S"]
        self.assertIsNone(unit["triggers"])
        self.assertFalse(any(unit["flags"]))
        self.assertIn("?", gl.format_summary(self.run_summary(lines[1:]), 1))

    def test_summary_presence_intervals(self):
        lines = [stored(self.at(10), signed("L,P,1,10000,on,4,812")),
                 stored(self.at(40), signed("L,P,2,40000,off")),
                 stored(self.at(100), signed("L,P,3,100000,on,2,500")),
                 stored(self.at(110), signed("L,P,4,110000,off"))]
        unit = self.run_summary(lines)["units"]["P"]
        self.assertEqual([(i["start"], i["end"], i["gate"], i["energy"]) for i in unit["intervals"]],
                         [(self.at(10), self.at(40), 4, 812), (self.at(100), self.at(110), 2, 500)])
        self.assertEqual(unit["present_seconds"], 40.0)

    def test_summary_window_rejected_and_stats(self):
        lines = [stored(self.START - dt.timedelta(hours=3), "H,-,rejected,9"),
                 stored(self.at(5), "H,-,rejected,2"),
                 stored(self.at(6), "H,-,rejected,1"),
                 stored(self.at(60), signed("L,S,1,60000,stats,100,0,0,0,0,1,0,0,-70,0,0,0,0")),
                 stored(self.at(120), signed("L,S,2,120000,stats,700,0,0,0,0,1,0,0,-66,0,0,0,0")),
                 stored(self.at(180), signed("L,S,3,180000,stats,1300,0,0,0,0,1,0,0,-65,0,0,0,0")),
                 stored(self.at(60), signed("L,P,1,60000,stats,100,100,0,0,0,0,0,0,-60,0,0,0,0")),
                 stored(self.at(120), signed("L,P,2,120000,stats,700,750,0,0,0,0,0,0,-61,0,0,0,0")),
                 stored(self.at(180), signed("L,P,3,180000,stats,1300,1400,0,0,0,0,0,0,-61,0,0,0,0")),
                 "garbage", stored(self.at(7), "L,S,1,1,off*0000")]
        result = self.run_summary(lines)
        self.assertEqual(result["rejected"], 3)
        self.assertEqual(result["units"]["S"]["stats"]["rssi"], -65)
        self.assertEqual(result["units"]["P"]["stats_deltas"]["answers"], 1300)
        self.assertIsNone(result["answer_loss"])  # 120 s of common time is too little
        self.assertNotIn("\U0001F600", gl.format_summary(result, 1))


class LossAndTriggerPeriodTests(unittest.TestCase):
    START = SummaryTests.START

    def at(self, seconds: float) -> dt.datetime:
        return self.START + dt.timedelta(seconds=seconds)

    @staticmethod
    def stats(unit: str, counter: int, accepted: int, answers: int, polls: int, uptime_ms: int | None = None) -> str:
        """A stats row; uptime defaults to one row a minute from boot. Counters are sent as 16 bits."""
        uptime = counter * 60000 if uptime_ms is None else uptime_ms
        return signed(f"L,{unit},{counter},{uptime},stats,{accepted & 0xFFFF},{answers & 0xFFFF},0,0,0,0,0,0,-60,"
                      f"{polls & 0xFFFF},0,0,0")

    def run_summary(self, lines: list[str]):
        return gl.compute_summary(lines, self.START - dt.timedelta(hours=1), self.at(3600))

    def link(self, unit: str, walls: list[float], boot_wall: float, rate: dict[str, float], first: int = 1,
             offsets: dict[str, int] | None = None) -> list[str]:
        """Stats rows of one unit booted at boot_wall (seconds into the test), one per entry of walls, with
        each cumulative counter equal to its rate per second times the uptime, plus an optional offset."""
        offsets = offsets or {}
        lines = []
        for counter, wall in enumerate(walls, start=first):
            uptime_s = wall - boot_wall
            counts = {name: offsets.get(name, 0) + round(rate.get(name, 0) * uptime_s)
                      for name in ("accepted", "answers", "polls")}
            lines.append(stored(self.at(wall), self.stats(unit, counter, counts["accepted"], counts["answers"],
                                                          counts["polls"], round(uptime_s * 1000))))
        return lines

    def assert_near_zero(self, loss: float | None):
        self.assertIsNotNone(loss)
        self.assertLessEqual(abs(loss), 0.02)

    def test_stats_row_fields_named(self):
        row = gl.parse_log_line(signed("L,P,7,1007,stats,9029,700,1,2,3,4,5,9,-67,10,11,12,6"))
        values = dict(zip(gl.STATS_NAMES, row["fields"]))
        self.assertEqual((values["rssi"], values["polls"], values["crc_rejects"], values["link_faults"],
                          values["retired"]), ("-67", "10", "11", "12", "6"))
        self.assertIsNone(gl.parse_log_line(signed("L,P,7,1007,stats,9029,700,1,2,3,4,5,9,-67")))

    def counted(self, unit: str, walls: list[float], boot_wall: float, counts_at, first: int = 1) -> list[str]:
        """Stats rows of one unit booted at boot_wall, one per entry of walls, with the cumulative counts
        counts_at(wall) returns (a dict of accepted, answers and polls since that boot)."""
        lines = []
        for counter, wall in enumerate(walls, start=first):
            counts = counts_at(wall)
            lines.append(stored(self.at(wall), self.stats(unit, counter, round(counts.get("accepted", 0)),
                                                          round(counts.get("answers", 0)),
                                                          round(counts.get("polls", 0)),
                                                          round((wall - boot_wall) * 1000))))
        return lines

    @staticmethod
    def every_minute(first: float, last: float) -> list[float]:
        walls, wall = [], first
        while wall <= last:
            walls.append(wall)
            wall += 60
        return walls

    def perfect(self, s_walls, p_walls, s_boot=0, p_boot=1) -> list[str]:
        return (self.link("S", s_walls, s_boot, {"polls": 10, "accepted": 10})
                + self.link("P", p_walls, p_boot, {"accepted": 10, "answers": 10}))

    def assert_loss_line_not_flagged(self, result):
        self.assertNotIn("%  inconsistent", gl.format_summary(result, 1))

    def test_loss_across_a_secondary_restart(self):
        # A perfect link at 10 polls a second. S restarts at 610 s; P (booted at 1 s) runs throughout.
        perfect_s = {"polls": 10, "accepted": 10}
        lines = self.link("S", self.every_minute(60, 600), 0, perfect_s)
        lines.append(stored(self.at(610), signed("L,S,0,0,boot,secondary,0000ABCD,defaults")))
        lines += self.link("S", self.every_minute(670, 1810), 610, perfect_s)
        lines += self.link("P", self.every_minute(61, 1801), 1, {"accepted": 10, "answers": 10})
        result = self.run_summary(sorted(lines))
        self.assertEqual(result["stretches"], 2)
        self.assert_near_zero(result["poll_loss"])
        self.assert_near_zero(result["answer_loss"])
        self.assert_loss_line_not_flagged(result)

    def test_no_pair_across_a_restart_whose_rows_were_lost(self):
        # S restarts at 100 s after one stats row (uptime 60 s). Its first row after the restart (uptime
        # 60 s again) is lost, so the next one it sends has a higher uptime (120 s) than the row before
        # the restart. Only the boot row shows the restart; the two rows must not make a pair.
        perfect_s = {"polls": 10, "accepted": 10}
        lines = self.link("S", [60], 0, perfect_s)
        lines.append(stored(self.at(100), signed("L,S,0,0,boot,secondary,0000ABCD,defaults")))
        lines += self.link("S", self.every_minute(220, 1300), 100, perfect_s, first=2)
        lines += self.link("P", self.every_minute(61, 1321), 1, {"accepted": 10, "answers": 10})
        result = self.run_summary(sorted(lines))
        self.assertEqual(result["units"]["S"]["stats_pairs"], 18)
        self.assert_near_zero(result["poll_loss"])
        self.assert_near_zero(result["answer_loss"])

    def test_loss_with_the_units_out_of_phase(self):
        # The review's edge case as given: S rows at 60, 120 and 180 s, P (booted at 59 s) at 119 and 179 s.
        lines = self.perfect([60, 120, 180], [119, 179], p_boot=59)
        result = self.run_summary(sorted(lines))
        self.assertAlmostEqual(result["common_s"], 60)
        self.assertIsNone(result["poll_loss"])
        self.assertIsNone(result["answer_loss"])
        # Twenty minutes of the same, still 59 s out of phase.
        result = self.run_summary(sorted(self.perfect(self.every_minute(60, 1260), self.every_minute(119, 1259),
                                                      p_boot=59)))
        self.assert_near_zero(result["poll_loss"])
        self.assert_near_zero(result["answer_loss"])

    def test_short_common_time_gives_no_figure(self):
        # A perfect link logged for five minutes: too little common time for a figure that means anything.
        result = self.run_summary(sorted(self.perfect(self.every_minute(60, 300), self.every_minute(61, 301))))
        self.assertIsNone(result["poll_loss"])
        self.assertIsNone(result["answer_loss"])
        text = gl.format_summary(result, 1)
        self.assertIn("poll loss while linked (polls the secondary built that the primary did not accept): "
                      f"n/a (needs 15 minutes of common time, have {result['common_s']:.0f} s)\n", text)

    def test_thirty_minute_perfect_link_and_its_uncertainty(self):
        result = self.run_summary(sorted(self.perfect(self.every_minute(60, 1800), self.every_minute(61, 1801))))
        self.assertEqual(result["stretches"], 1)
        self.assertLessEqual(result["uncertainty"], 0.018)
        self.assertAlmostEqual(result["poll_loss"], 0.0)
        text = gl.format_summary(result, 1)
        self.assertIn("did not accept): 0.0% (+/- 1.8%)\n", text)
        self.assertIn("These exclude time the link was down or a board was off", text)

    def test_uncertainty_grows_with_the_number_of_common_stretches(self):
        one = self.run_summary(sorted(self.perfect(self.every_minute(60, 1800), self.every_minute(61, 1801))))
        # The same half hour with the primary off from 630 s to 1230 s: two stretches, less common time.
        def secondary(wall):
            up = min(wall, 630) - 1 + max(0, wall - 1230)
            return {"polls": 10 * (wall - 1), "accepted": 10 * up}
        lines = self.link("P", self.every_minute(60, 600), 0, {"accepted": 10, "answers": 10})
        lines.append(stored(self.at(1230), signed("L,P,0,0,boot,primary,0000ABCF,defaults")))
        lines += self.link("P", self.every_minute(1290, 1800), 1230, {"accepted": 10, "answers": 10})
        lines += self.counted("S", self.every_minute(61, 1801), 1, secondary)
        two = self.run_summary(sorted(lines))
        self.assertEqual((one["stretches"], two["stretches"]), (1, 2))
        self.assertAlmostEqual(two["uncertainty"], 30 * 2 / two["common_s"])
        self.assertGreater(two["uncertainty"], one["uncertainty"])

    def test_loss_ignores_time_the_secondary_was_unplugged(self):
        # 30 minutes, perfect link. The USB-powered secondary is unplugged from 630 s to 1230 s: it is off,
        # and the logger hears neither board (the primary's rows reach it only through the secondary).
        def primary(wall):
            up = min(wall, 630) - 1 + max(0, wall - 1230)
            return {"accepted": 10 * up, "answers": 10 * up}
        lines = self.link("S", self.every_minute(60, 600), 0, {"polls": 10, "accepted": 10})
        lines.append(stored(self.at(1230), signed("L,S,0,0,boot,secondary,0000ABCE,defaults")))
        lines += self.link("S", self.every_minute(1290, 1800), 1230, {"polls": 10, "accepted": 10})
        lines += self.counted("P", self.every_minute(61, 601), 1, primary)
        lines += self.counted("P", self.every_minute(1261, 1801), 1, primary, first=22)
        result = self.run_summary(sorted(lines))
        self.assert_near_zero(result["poll_loss"])
        self.assert_near_zero(result["answer_loss"])
        self.assert_loss_line_not_flagged(result)
        self.assertEqual(result["units"]["P"]["stats_skipped"], 1)  # 601 s to 1261 s is no pair

    def test_loss_ignores_time_the_primary_was_off(self):
        def secondary(wall):
            up = min(wall, 630) - 1 + max(0, wall - 1230)
            return {"polls": 10 * (wall - 1), "accepted": 10 * up}
        lines = self.link("P", self.every_minute(60, 600), 0, {"accepted": 10, "answers": 10})
        lines.append(stored(self.at(1230), signed("L,P,0,0,boot,primary,0000ABCF,defaults")))
        lines += self.link("P", self.every_minute(1290, 1800), 1230, {"accepted": 10, "answers": 10})
        lines += self.counted("S", self.every_minute(61, 1801), 1, secondary)
        result = self.run_summary(sorted(lines))
        self.assert_near_zero(result["poll_loss"])
        self.assert_near_zero(result["answer_loss"])
        self.assert_loss_line_not_flagged(result)

    def test_real_loss_during_common_time_is_reported(self):
        def secondary(wall):
            up = min(wall, 630) - 1 + max(0, wall - 1230)
            return {"polls": 10 * (wall - 1), "accepted": 8 * up}
        lines = self.link("P", self.every_minute(60, 600), 0, {"accepted": 10, "answers": 10})
        lines.append(stored(self.at(1230), signed("L,P,0,0,boot,primary,0000ABCF,defaults")))
        lines += self.link("P", self.every_minute(1290, 1800), 1230, {"accepted": 10, "answers": 10})
        lines += self.counted("S", self.every_minute(61, 1801), 1, secondary)
        result = self.run_summary(sorted(lines))
        self.assertAlmostEqual(result["answer_loss"], 0.2, delta=0.02)
        self.assert_near_zero(result["poll_loss"])

    def test_pairs_too_far_apart_are_skipped(self):
        # Half an hour of rows, a two-hour logger gap (both boards keep running), then another half hour.
        # True poll loss 1%. Across the gap the 16-bit counters wrap several times, so those rows make no pair.
        def rows(unit, boot, rates):
            walls = self.every_minute(boot + 60, boot + 1800) + self.every_minute(boot + 9060, boot + 10800)
            return self.counted(unit, walls, boot, lambda wall: {k: v * (wall - boot) for k, v in rates.items()})
        lines = rows("S", 0, {"polls": 10, "accepted": 9.9}) + rows("P", 1, {"accepted": 9.9, "answers": 9.9})
        result = gl.compute_summary(sorted(lines), self.START, self.at(12000))
        self.assertAlmostEqual(result["poll_loss"], 0.01, delta=0.002)
        self.assert_near_zero(result["answer_loss"])
        self.assertEqual((result["units"]["S"]["stats_skipped"], result["units"]["P"]["stats_skipped"]), (1, 1))
        self.assertIn("stats pairs skipped: 1 ", gl.format_summary(result, 1))

    def test_half_the_polls_lost(self):
        lines = (self.link("S", self.every_minute(60, 1200), 0, {"polls": 10, "accepted": 5})
                 + self.link("P", self.every_minute(61, 1201), 1, {"accepted": 5, "answers": 5}))
        result = self.run_summary(sorted(lines))
        self.assertAlmostEqual(result["poll_loss"], 0.5)
        self.assertAlmostEqual(result["answer_loss"], 0.0)
        text = gl.format_summary(result, 1)
        self.assertIn("poll loss while linked (polls the secondary built that the primary did not accept): 50.0% (+/- ",
                      text)
        self.assertIn("answers the primary handed to its radio that the secondary did not accept): 0.0% (+/- ", text)

    def test_a_fifth_of_the_answers_lost(self):
        lines = (self.link("S", self.every_minute(60, 1200), 0, {"polls": 10, "accepted": 8})
                 + self.link("P", self.every_minute(61, 1201), 1, {"accepted": 10, "answers": 10}))
        result = self.run_summary(sorted(lines))
        self.assertAlmostEqual(result["poll_loss"], 0.0)
        self.assertAlmostEqual(result["answer_loss"], 0.2)
        self.assertIn("did not accept): 20.0% (+/- ", gl.format_summary(result, 1))

    def test_loss_counters_wrap_at_16_bits(self):
        # Every counter passes 65535 between the first and second rows.
        lines = (self.link("S", self.every_minute(60, 1200), 0, {"polls": 10, "accepted": 10},
                           offsets={"polls": 64400, "accepted": 64400})
                 + self.link("P", self.every_minute(61, 1201), 1, {"accepted": 10, "answers": 10},
                             offsets={"accepted": 64300, "answers": 64350}))
        result = self.run_summary(sorted(lines))
        self.assertEqual(result["units"]["S"]["stats_deltas"]["polls"], 11400)
        self.assertEqual(result["units"]["P"]["stats_deltas"]["answers"], 11400)
        self.assertAlmostEqual(result["poll_loss"], 0.0)
        self.assertAlmostEqual(result["answer_loss"], 0.0)

    def test_loss_needs_a_rate_to_divide_by(self):
        # Only the secondary's rows: no common time.
        only_s = self.link("S", self.every_minute(60, 1200), 0, {"polls": 10, "accepted": 0})
        result = self.run_summary(only_s)
        self.assertIsNone(result["poll_loss"])
        self.assertIsNone(result["answer_loss"])
        # The primary accepts 9 polls a second but sends no answers, so the secondary accepts none:
        # answer loss n/a, poll loss known.
        lines = only_s + self.link("P", self.every_minute(61, 1201), 1, {"accepted": 9})
        result = self.run_summary(sorted(lines))
        self.assertAlmostEqual(result["poll_loss"], 0.1)
        self.assertIsNone(result["answer_loss"])
        self.assertIn("did not accept): n/a (nothing to divide by)", gl.format_summary(result, 1).split("answer loss")[1])
        # A single stats row per unit gives nothing.
        one_each = self.link("S", [60], 0, {"polls": 10}) + self.link("P", [61], 1, {"accepted": 10})
        result = self.run_summary(sorted(one_each))
        self.assertIsNone(result["poll_loss"])
        self.assertIsNone(result["answer_loss"])

    def test_impossible_loss_is_printed_and_flagged(self):
        lines = (self.link("S", self.every_minute(60, 1200), 0, {"polls": 10, "accepted": 10})
                 + self.link("P", self.every_minute(61, 1201), 1, {"accepted": 15, "answers": 10}))
        result = self.run_summary(sorted(lines))
        self.assertAlmostEqual(result["poll_loss"], -0.5)
        text = gl.format_summary(result, 1)
        self.assertRegex(text, r"did not accept\): -50\.0% \(\+/- [0-9.]+%\)  inconsistent\n")
        self.assertIn("did not accept): 0.0% (+/- ", text.split("answer loss")[1])

    def sec(self, unit: str, counter: int, present: int, peaks: list[int]) -> str:
        return signed(f"L,{unit},{counter},{counter * 1000},sec,{present},10," + ",".join(map(str, peaks)))

    @staticmethod
    def host(unit: str, triggers: list[int]) -> str:
        return f"H,{unit},triggers,saved,0,15," + ",".join(map(str, triggers))

    def test_each_second_judged_by_the_table_then(self):
        quiet = [0] * 16
        quiet[3] = 100
        low, high = [1000] * 16, [1000] * 16
        low[3], high[3] = 120, 1000
        # 100 is above 75% of 120 but not of 1000. Seconds under the high table must not be flagged
        # because a later table is low, and the other way round.
        lines = [stored(self.at(0), self.host("S", high)),
                 stored(self.at(1), self.sec("S", 1, 0, quiet)),
                 stored(self.at(2), self.host("S", low)),
                 stored(self.at(3), self.sec("S", 3, 1, quiet))]  # present: not judged
        unit = self.run_summary(lines)["units"]["S"]
        self.assertFalse(unit["flags"][3])
        self.assertEqual(unit["triggers"][3], 120)  # the latest table is shown
        lines.append(stored(self.at(4), self.sec("S", 4, 0, quiet)))
        unit = self.run_summary(lines)["units"]["S"]
        self.assertTrue(unit["flags"][3])
        self.assertEqual([(p["seconds"], p["flagged"]) for p in unit["periods"]], [(1, []), (1, [3])])
        # Flagged under a low table, then the table is raised: the flag stays (it was above then).
        lines = [stored(self.at(0), self.host("S", low)),
                 stored(self.at(1), self.sec("S", 1, 0, quiet)),
                 stored(self.at(2), self.host("S", high)),
                 stored(self.at(3), self.sec("S", 3, 0, quiet))]
        unit = self.run_summary(lines)["units"]["S"]
        self.assertTrue(unit["flags"][3])
        self.assertEqual([p["flagged"] for p in unit["periods"]], [[3], []])

    def test_set_row_changes_the_table_in_effect(self):
        quiet = [0] * 16
        quiet[5] = 500
        table = [1000] * 16
        lines = [stored(self.at(0), self.host("P", table)),
                 stored(self.at(1), self.sec("P", 1, 0, quiet)),     # 500 of 1000: fine
                 stored(self.at(2), signed("L,P,2,2000,set,gate 5 600")),
                 stored(self.at(3), self.sec("P", 3, 0, quiet))]     # 500 of 600: above 75%
        unit = self.run_summary(lines)["units"]["P"]
        self.assertTrue(unit["flags"][5])
        self.assertEqual([p["flagged"] for p in unit["periods"]], [[], [5]])

    def test_unknown_table_only_for_its_period(self):
        quiet = [0] * 16
        quiet[3] = 100
        low = [1000] * 16
        low[3] = 120
        lines = [stored(self.at(1), self.sec("S", 1, 0, quiet)),           # no table known yet
                 stored(self.at(2), self.host("S", low)),
                 stored(self.at(3), self.sec("S", 3, 0, quiet)),
                 stored(self.at(4), signed("L,S,4,4000,set,defaults")),    # the tool cannot know the defaults
                 stored(self.at(5), self.sec("S", 5, 0, quiet))]
        result = self.run_summary(lines)
        unit = result["units"]["S"]
        self.assertTrue(unit["flags"][3])
        periods = [(p["settings"] is not None, p["flagged"]) for p in unit["periods"]]
        self.assertEqual(periods, [(False, []), (True, [3]), (False, [])])
        text = gl.format_summary(result, 1)
        lines_out = [line for line in text.splitlines() if " s  " in line]
        self.assertEqual(len(lines_out), 3)
        self.assertTrue(lines_out[0].endswith("table unknown: ?"))
        self.assertTrue(lines_out[1].endswith("gates above 75%: 3"))
        self.assertTrue(lines_out[2].endswith("table unknown: ?"))


class LinkSim:
    """Two boards and a logger simulated in one-second steps, producing the stored lines the logger
    would write. Each board makes a sec row every second of its uptime and a stats row every 60 s of
    it, from boot. The secondary builds 10 polls a second while powered; while linked (both powered
    and the radio passing) the primary accepts and answers all 10 and the secondary accepts them
    (less answer_loss). The primary's rows go into a 16-row queue that drops its oldest row when full
    and is emptied over the link whenever linked; they are recorded only if the logger is running
    then. The secondary's own rows are recorded whenever it is powered and the logger is running. The
    secondary prints `link up` when linked again and `link lost` after 3 s without the link.

    `logged` says whether the logger is running in a given second; stopping it loses whatever both
    boards print meanwhile. `deaf` lists (start, length) intervals in seconds, at 0.1 s resolution,
    when the primary does not answer (a light sequence): the secondary polls at every tenth of a
    second, a poll in a deaf interval is not answered, and the primary's queued rows are released at
    the last answered poll of a second, its rows of that second only if the poll at its end is
    answered. With no deaf interval every row is released at the end of its second."""

    START = dt.datetime(2026, 12, 3, 9, 0, tzinfo=UTC)

    def __init__(self, seconds: int = 1800, primary_on=None, secondary_on=None, logged=None, radio=None,
                 answer_loss: float = 0.0, drop_up_rows: bool = False, deaf=()):
        always = lambda t: True
        self.seconds = seconds
        self.on = {"P": primary_on or always, "S": secondary_on or always}
        self.logged = logged or always
        self.radio = radio or always
        self.answer_loss = answer_loss
        self.drop_up_rows = drop_up_rows
        self.deaf = list(deaf)
        self.released: dict[int, int] = {}  # receipt second -> primary rows released then

    def at(self, t: float) -> dt.datetime:
        return self.START + dt.timedelta(seconds=t)

    def run(self) -> list[str]:
        lines: list[str] = []
        state = {unit: {"on": False, "boot": 0, "row": 0, "accepted": 0, "answers": 0, "polls": 0}
                 for unit in ("P", "S")}
        queue: deque = deque(maxlen=16)
        link_up, last_linked = False, 0

        def row(unit: str, t: int, kind: str, fields: str = "") -> str:
            st = state[unit]
            st["row"] = (st["row"] + 1) & 0xFFFF
            body = f"L,{unit},{st['row']},{(t - st['boot']) * 1000},{kind}" + (f",{fields}" if fields else "")
            return signed(body)

        for t in range(1, self.seconds + 1):
            made = {"P": [], "S": []}
            for unit in ("P", "S"):
                st = state[unit]
                powered = self.on[unit](t)
                if powered and not st["on"]:
                    st.update(on=True, boot=t, row=-1, accepted=0, answers=0, polls=0)
                    role = "primary" if unit == "P" else "secondary"
                    made[unit].append(row(unit, t, "boot", f"{role},0000000{'A' if unit == 'P' else 'B'},defaults"))
                    if unit == "P":
                        queue.clear()
                    else:
                        link_up = False
                elif not powered and st["on"]:
                    st["on"] = False
                    if unit == "P":
                        queue.clear()  # the queue is in RAM
            radio_up = state["P"]["on"] and state["S"]["on"] and self.radio(t)
            # Polls at tenths of a second through the second ending at t; a deaf primary misses them.
            answered = [k for k in range(1, 11) if radio_up and not any(
                start <= t - 1 + k / 10 < start + length - 1e-9 for start, length in self.deaf)]
            linked = bool(answered)
            if state["S"]["on"]:
                state["S"]["polls"] += 10
                if linked:
                    state["S"]["accepted"] += round(len(answered) * (1 - self.answer_loss))
            if linked:
                state["P"]["accepted"] += len(answered)
                state["P"]["answers"] += len(answered)
                last_linked = t
            for unit in ("P", "S"):
                st = state[unit]
                if not st["on"] or t == st["boot"]:
                    continue
                made[unit].append(row(unit, t, "sec", "0,10," + ",".join(["0"] * 16)))
                if (t - st["boot"]) % 60 == 0:
                    made[unit].append(row(unit, t, "stats",
                                          f"{st['accepted'] & 0xFFFF},{st['answers'] & 0xFFFF},0,0,0,0,0,0,-60,"
                                          f"{st['polls'] & 0xFFFF},0,0,0"))
            if state["S"]["on"]:
                if linked and not link_up:
                    link_up = True
                    if not self.drop_up_rows:
                        made["S"].append(row("S", t, "link", "up"))
                elif link_up and not linked and t - last_linked >= 3:
                    link_up = False
                    made["S"].append(row("S", t, "link", "lost"))
            if linked and answered[-1] < 10:
                # Deaf from part way through the second: rows queued earlier leave at the last answered
                # poll, and this second's rows wait.
                if self.logged(t) and queue:
                    self.released[t] = len(queue)
                    lines += [stored(self.at(t - 1 + answered[-1] / 10), line) for line in queue]
                queue.clear()
                queue.extend(made["P"])
            else:
                queue.extend(made["P"])
                if linked:
                    if self.logged(t):
                        self.released[t] = len(queue)
                        lines += [stored(self.at(t), line) for line in queue]
                    queue.clear()
            if state["S"]["on"] and self.logged(t):
                lines += [stored(self.at(t), line) for line in made["S"]]
        return lines

    def summary(self, start: float | None = None) -> dict:
        lines = self.run()
        begin = self.START - dt.timedelta(hours=1) if start is None else self.at(start)
        return gl.compute_summary(lines, begin, self.at(self.seconds))


class LinkOutageTests(unittest.TestCase):
    """Outages judged by whether the primary's rows were arriving, on simulated runs."""

    def assert_near(self, value, expected, delta, message=None):
        self.assertIsNotNone(value, message)
        self.assertAlmostEqual(value, expected, delta=delta, msg=message)

    def test_perfect_link_has_no_outage(self):
        result = LinkSim().summary()
        self.assertEqual(result["outages"], [])
        self.assert_near(result["running_s"], 1798, 2)
        text = gl.format_summary(result, 1)
        self.assertIn("link down: 0 outage(s), 0 s of 1798 s logged (0.0%)", text)
        self.assertNotIn("NOTE:", text)
        self.assert_near(result["poll_loss"], 0.0, 0.02)

    def test_outages_of_100_s_5_min_and_10_min(self):
        for seconds in (100, 300, 600):
            with self.subTest(outage_s=seconds):
                sim = LinkSim(radio=lambda t, s=seconds: not 600 <= t < 600 + s)
                result = sim.summary()
                self.assertEqual(len(result["outages"]), 1)
                self.assert_near(result["down_s"], seconds, 5)
                self.assert_near(result["down_fraction"], seconds / 1798, 0.005)
                text = gl.format_summary(result, 1)
                self.assertIn(f"link down: 1 outage(s), {result['down_s']:.0f} s of ", text)
                self.assertIn("NOTE: the link was down for", text)
                self.assert_near(result["poll_loss"], 0.0, 0.02)
                self.assert_near(result["answer_loss"], 0.0, 0.02)

    def test_queued_rows_released_at_reconnection_neither_create_nor_hide_an_outage(self):
        sim = LinkSim(radio=lambda t: not 600 <= t < 700)
        result = sim.summary()
        self.assertEqual(sim.released[700], 16)  # the full queue arrives at once
        self.assertEqual(len(result["outages"]), 1)
        self.assert_near(result["down_s"], 100, 5)

    def test_twenty_ten_second_outages(self):
        down = {t for k in range(20) for t in range(100 + 80 * k, 110 + 80 * k)}
        result = LinkSim(radio=lambda t: t not in down).summary()
        self.assertEqual(len(result["outages"]), 20)
        self.assert_near(result["down_s"], 200, 25)

    def test_one_second_dropouts_are_loss_not_outages(self):
        result = LinkSim(radio=lambda t: t % 10 != 0).summary()
        self.assertEqual(result["outages"], [])
        self.assert_near(result["poll_loss"], 0.1, 0.02)
        self.assert_near(result["answer_loss"], 0.0, 0.02)

    def test_outage_in_progress_when_the_window_starts(self):
        # Down from the start of the run until 600 s; the window starts at 300 s.
        result = LinkSim(radio=lambda t: t >= 600).summary(start=300)
        self.assertEqual(len(result["outages"]), 1)
        outage = result["outages"][0]
        self.assertTrue(outage["at_start"])
        self.assert_near(outage["seconds"], 300, 5)
        self.assertIn("(at the start of the logged time)", gl.format_summary(result, 1))

    def test_primary_off_for_the_whole_window(self):
        result = LinkSim(primary_on=lambda t: False).summary()
        self.assertEqual(len(result["outages"]), 1)
        self.assert_near(result["down_fraction"], 1.0, 0.001)
        self.assertTrue(result["outages"][0]["at_start"] and result["outages"][0]["at_end"])
        self.assertIsNone(result["poll_loss"])
        self.assertIsNone(result["answer_loss"])
        self.assertIn("(at the start of the logged time; still down at the end of the logged time)",
                      gl.format_summary(result, 1))

    def test_secondary_restart_while_the_primary_is_off(self):
        # The primary is off from 300 s to 1500 s; the secondary restarts at 400 s (off for 10 s).
        result = LinkSim(primary_on=lambda t: not 300 <= t < 1500,
                         secondary_on=lambda t: not 400 <= t < 410).summary()
        self.assertEqual(len(result["outages"]), 2)  # one each side of the restart
        self.assert_near(result["down_s"], 1190, 10)
        self.assert_near(result["down_fraction"], 0.67, 0.01)

    def test_logger_stopped_during_an_outage(self):
        # The link is down from 600 s to 1000 s; the logger is stopped from 700 s to 900 s.
        result = LinkSim(radio=lambda t: not 600 <= t < 1000, logged=lambda t: not 700 <= t < 900).summary()
        self.assertEqual(len(result["outages"]), 2)
        self.assert_near(result["down_s"], 200, 5)
        self.assert_near(result["running_s"], 1598, 3)
        flags = [(o["at_start"], o["at_end"]) for o in result["outages"]]
        self.assertEqual(flags, [(False, True), (True, False)])

    def test_secondary_unplugged_is_not_an_outage(self):
        result = LinkSim(secondary_on=lambda t: not 600 <= t < 1200).summary()
        self.assertEqual(result["outages"], [])
        self.assert_near(result["running_s"], 1198, 3)
        self.assert_near(result["poll_loss"], 0.0, 0.02)

    def test_a_dropped_link_up_row_changes_nothing(self):
        radio = lambda t: not 600 <= t < 900
        with_rows = LinkSim(radio=radio).summary()
        without = LinkSim(radio=radio, drop_up_rows=True).summary()
        self.assertEqual(with_rows["outages"], without["outages"])
        self.assertEqual(with_rows["down_s"], without["down_s"])
        self.assertEqual(with_rows["link_lost_rows"], 1)

    def test_pairs_overlapping_short_outages_are_left_out_of_the_loss(self):
        # 30 s and 70 s outages (the 70 s one loses a primary stats row from the full queue, so the
        # primary's pair across it is 120 s long and still valid).
        for seconds in (30, 70):
            with self.subTest(outage_s=seconds):
                result = LinkSim(radio=lambda t, s=seconds: not 590 <= t < 590 + s).summary()
                self.assertEqual(len(result["outages"]), 1)
                self.assert_near(result["poll_loss"], 0.0, 0.02)
                self.assert_near(result["answer_loss"], 0.0, 0.02)

    def test_short_logger_stop_is_not_an_outage(self):
        # Linked throughout; the logger is stopped from 600 s to 630 s (re-run, port reopened).
        result = LinkSim(logged=lambda t: not 600 <= t < 630).summary()
        self.assertEqual(result["outages"], [])
        self.assert_near(result["running_s"], 1798 - 30, 2)
        self.assertNotIn("NOTE:", gl.format_summary(result, 1))

    def test_100s_logger_stop_is_not_an_outage(self):
        result = LinkSim(logged=lambda t: not 600 <= t < 700).summary()
        self.assertEqual(result["outages"], [])
        self.assert_near(result["running_s"], 1798 - 100, 2)
        self.assertNotIn("NOTE:", gl.format_summary(result, 1))

    def test_repeated_logger_stops_are_not_outages(self):
        # Five 100 s stops (for example the computer sleeping), linked throughout.
        stopped = {t for k in range(5) for t in range(200 + 300 * k, 300 + 300 * k)}
        result = LinkSim(logged=lambda t: t not in stopped).summary()
        self.assertEqual(result["outages"], [])
        # Each stop of N s removes N + 1 s: the time from the last row before it to the first after it.
        self.assert_near(result["running_s"], 1798 - 505, 3)
        text = gl.format_summary(result, 1)
        self.assertIn("link down: 0 outage(s), 0 s of ", text)
        self.assertNotIn("NOTE:", text)
        self.assert_near(result["poll_loss"], 0.0, 0.02)
        self.assert_near(result["answer_loss"], 0.0, 0.02)

    def test_outage_cut_by_short_logger_stop(self):
        # The link is down from 600 s to 800 s; the logger is stopped from 690 s to 720 s.
        result = LinkSim(radio=lambda t: not 600 <= t < 800, logged=lambda t: not 690 <= t < 720).summary()
        self.assertEqual(len(result["outages"]), 2)
        self.assert_near(result["down_s"], 170, 5)
        flags = [(o["at_start"], o["at_end"]) for o in result["outages"]]
        self.assertEqual(flags, [(False, True), (True, False)])
        stop_begin, stop_end = LinkSim.START + dt.timedelta(seconds=690), LinkSim.START + dt.timedelta(seconds=720)
        for outage in result["outages"]:
            self.assertTrue(outage["end"] < stop_begin or outage["start"] >= stop_end)  # none of the stop
        self.assert_near(result["running_s"], 1798 - 30, 2)
        text = gl.format_summary(result, 1)
        self.assertIn("(still down at the end of the logged time)", text)
        self.assertIn("(at the start of the logged time)", text)

    def test_jp_sequence_is_listed_as_short_outage(self):
        # A JP sequence (5.5 s, the primary deaf throughout) every 3 minutes for 30 minutes, starting
        # at a different tenth of a second each time.
        deaf = [(180 * k + 30 + k / 10, 5.5) for k in range(10)]
        result = LinkSim(deaf=deaf).summary()
        outages = result["outages"]
        self.assertEqual(len(outages), 10)
        for outage in outages:
            self.assertGreater(outage["seconds"], 5)
            self.assertLess(outage["seconds"], 8)
            self.assertTrue(outage["short"])
        self.assertEqual(result["short_outages"], 10)
        self.assertAlmostEqual(result["short_s"], result["down_s"])
        text = gl.format_summary(result, 1)
        self.assertIn(f"  of which short (10 s or less): 10, {result['short_s']:.0f} s", text)
        listed = [line for line in text.splitlines() if line.startswith("  from ")]
        self.assertEqual(len(listed), gl.OUTAGES_LISTED)
        for line in listed:
            self.assertIn("(short: possibly a light sequence, during which the primary does not answer)", line)

    def test_long_outage_has_no_short_hint(self):
        result = LinkSim(radio=lambda t: not 600 <= t < 700).summary()
        self.assertEqual(len(result["outages"]), 1)
        self.assertFalse(result["outages"][0]["short"])
        text = gl.format_summary(result, 1)
        self.assertNotIn("short: possibly", text)
        self.assertIn("  of which short (10 s or less): 0, 0 s", text)

    def test_real_answer_loss_while_linked(self):
        result = LinkSim(answer_loss=0.2, radio=lambda t: not 600 <= t < 900).summary()
        self.assert_near(result["answer_loss"], 0.2, 0.02)
        self.assert_near(result["poll_loss"], 0.0, 0.02)


class _Sink:
    def __init__(self):
        self.text = ""

    def write(self, text: str) -> int:
        self.text += text
        return len(text)

    def flush(self) -> None:
        pass


class LoggerTests(unittest.TestCase):
    def test_logger_survives_port_error(self):
        use_test_tags(self)
        first = FakePort([b"R,3,sent,tq1\nR,3,begin\nstate=off\n" + README_OFF.encode()[:8], OSError("device gone")])
        later_line = signed("L,S,6,2234,off")
        second = FakePort([later_line.encode() + b"\n"])
        ports = [first, second]
        opened = []

        def factory():
            port = ports.pop(0)
            opened.append(port)
            return port

        clock = FakeClock()
        wall = WallClock(dt.datetime(2026, 12, 3, 9, 0, tzinfo=UTC))
        with tempfile.TemporaryDirectory() as name:
            logger = gl.Logger(Path(name), factory, clock=clock, sleep=clock.sleep, wallclock=wall,
                               query_on_open=False, out=_Sink(), discard_seconds=0)
            self.addCleanup(logger.writer.close)
            done = []
            logger.step()  # opens the first port
            logger.submit("p status", lambda status, text: done.append((status, text)))
            for _ in range(6):
                logger.step()
            self.assertEqual(done, [("error", "port lost during reply")])
            self.assertTrue(first.closed)
            self.assertEqual(len(opened), 2)
            self.assertEqual(first.written, b"p:tq1 status\n")
            stored_lines = (Path(name) / "2026-12-03T09.csv").read_text().splitlines()
            self.assertEqual([line.split(",", 1)[1] for line in stored_lines], [later_line])

    def test_logger_writes_trigger_rows(self):
        use_test_tags(self)
        reply = TriggerReplyTests.GOOD
        boot = signed("L,P,0,40,boot,primary,0000ABCD,saved")
        port = FakePort([
            b"",
            boot.encode() + b"\n",
            reply.encode(),
            b"",
            b"",
            ("R,1,sent,tq1\nR,1,begin\n" + reply + framed_end(1, reply) + "\n").encode(),
        ])
        clock = FakeClock()
        wall = WallClock(dt.datetime(2026, 12, 3, 9, 0, tzinfo=UTC))

        def read(n, original=port.read):
            clock.now += 0.6
            return original(n)

        port.read = read
        with tempfile.TemporaryDirectory() as name:
            logger = gl.Logger(Path(name), lambda: port, clock=clock, sleep=clock.sleep, wallclock=wall,
                               query_on_open=True, out=_Sink())
            self.addCleanup(logger.writer.close)
            for _ in range(8):
                logger.step()
            self.assertEqual(port.written, b"detect show\np:tq1 detect show\n")
            stored_lines = (Path(name) / "2026-12-03T09.csv").read_text().splitlines()
            rest = [line.split(",", 1)[1] for line in stored_lines]
            self.assertEqual(rest[0], boot)
            self.assertTrue(rest[1].startswith("H,S,triggers,saved,1,12,900,"))
            self.assertTrue(rest[2].startswith("H,P,triggers,saved,1,12,900,"))
            self.assertEqual(len(rest), 3)

    def test_logger_requeries_triggers_after_set_row(self):
        use_test_tags(self)
        set_s = signed("L,S,9,9000,set,gate 5 600")
        set_p = signed("L,P,4,4000,set,range 1 12")
        port = FakePort([b"", (set_s + "\n" + set_s + "\n" + set_p + "\n").encode()])
        clock = FakeClock()
        wall = WallClock(dt.datetime(2026, 12, 3, 9, 0, tzinfo=UTC))
        with tempfile.TemporaryDirectory() as name:
            logger = gl.Logger(Path(name), lambda: port, clock=clock, sleep=clock.sleep, wallclock=wall,
                               query_on_open=False, out=_Sink(), discard_seconds=0)
            self.addCleanup(logger.writer.close)
            for _ in range(3):
                logger.step()
            # One query per unit: the second S set row finds the first query still waiting.
            queued = [command.tag for command in logger.runner.queue]
            if logger.runner.current is not None:
                queued.insert(0, logger.runner.current.tag)
            self.assertEqual(sorted(queued), ["triggers P", "triggers S"])

    def test_write_error_does_not_stop_logger(self):
        first, second = signed("L,S,6,2234,off"), signed("L,S,7,2235,off")
        port = FakePort([first.encode() + b"\n", second.encode() + b"\n"])
        clock = FakeClock()
        wall = WallClock(dt.datetime(2026, 12, 3, 9, 0, tzinfo=UTC))
        with tempfile.TemporaryDirectory() as name:
            blocker = Path(name) / "2026-12-03T09.csv"
            logger = gl.Logger(Path(name), lambda: port, clock=clock, sleep=clock.sleep, wallclock=wall,
                               query_on_open=False, out=_Sink(), discard_seconds=0)
            self.addCleanup(logger.writer.close)
            logger.step()
            blocker.mkdir()  # opening the hour's file now fails
            logger.step()
            self.assertEqual(logger.writer.write_errors, 1)
            blocker.rmdir()
            logger.step()
            stored_lines = blocker.read_text().splitlines()
            self.assertEqual([line.split(",", 1)[1] for line in stored_lines], [second])

            class Broken:
                def close(self):
                    raise OSError("disk gone")

            logger.writer.close()
            logger.writer._file = Broken()
            logger.writer.close()  # does not raise
            self.assertEqual(logger.writer.write_errors, 2)

    def test_prune_runs_without_writes(self):
        clock = FakeClock()
        wall = WallClock(dt.datetime(2026, 12, 3, 9, 30, tzinfo=UTC))
        with tempfile.TemporaryDirectory() as name:
            logger = gl.Logger(Path(name), lambda: FakePort([]), clock=clock, sleep=clock.sleep,
                               wallclock=wall, query_on_open=False, out=_Sink(), discard_seconds=0)
            self.addCleanup(logger.writer.close)
            old = Path(name) / "2026-12-01T09.csv"  # 48 h old now, 49 h old after the rollover
            old.write_text("x\n")
            logger.step()
            logger.step()
            self.assertTrue(old.exists())
            wall.now = dt.datetime(2026, 12, 3, 10, 0, 1, tzinfo=UTC)
            logger.step()
            self.assertFalse(old.exists())
            rows = (Path(name) / "2026-12-03T09.csv").read_text().splitlines()
            self.assertEqual([row.split(",", 1)[1] for row in rows], ["H,-,rejected,0"])

    def test_logger_discards_held_output_but_keeps_log_lines(self):
        use_test_tags(self)
        held = ("R,7,sent,tq1\nR,7,begin\nstate=off\n" + framed_end(7, "state=off\n") + "\n" +
                README_OFF + "\nR,0,refused,tq1,error x\nlink up\nL,S,5,1234,off*0000\n").encode()
        later = signed("L,S,6,2234,off")
        port = TimedPort([held, b"", b"", b"", b"R,8,sent,tq1\n",
                          ("R,8,begin\nok\n" + framed_end(8, "ok\n") + "\n" + later + "\n").encode(), b""])
        wall = WallClock(dt.datetime(2026, 12, 3, 9, 0, tzinfo=UTC))
        sink = _Sink()
        with tempfile.TemporaryDirectory() as name:
            logger = gl.Logger(Path(name), lambda: port, clock=port.clock, sleep=port.clock.sleep, wallclock=wall,
                               query_on_open=False, out=sink)
            self.addCleanup(logger.writer.close)
            done = []
            logger.step()  # opens the port
            logger.submit("p status", lambda status, text: done.append((status, text)))
            for _ in range(7):
                logger.step()
            self.assertEqual(port.reads_before_write, 4)  # nothing written in the first second
            self.assertEqual(port.written, b"p:tq1 status\n")
            self.assertEqual(done, [("ok", "ok\n")])
            stored_lines = (Path(name) / "2026-12-03T09.csv").read_text().splitlines()
            self.assertEqual([line.split(",", 1)[1] for line in stored_lines], [README_OFF, later])
            self.assertEqual(logger.rejected, 1)  # the damaged log line read in that second
            self.assertNotIn("link up", sink.text)
            self.assertNotIn("state=off", sink.text)

    def test_line_reader_reset_after_discard(self):
        port = TimedPort([README_OFF.encode() + b"\nR,7,be", b"", b"", b"",
                          b"gin\nstate=off\n", b""])
        wall = WallClock(dt.datetime(2026, 12, 3, 9, 0, tzinfo=UTC))
        sink = _Sink()
        with tempfile.TemporaryDirectory() as name:
            logger = gl.Logger(Path(name), lambda: port, clock=port.clock, sleep=port.clock.sleep, wallclock=wall,
                               query_on_open=False, out=sink)
            self.addCleanup(logger.writer.close)
            for _ in range(7):
                logger.step()
            self.assertFalse(logger.collector.busy)  # "R,7,be" + "gin" was not joined into a begin
            self.assertIn("gin\nstate=off\n", sink.text)
        # Direct mode resets its reader at the end of the discard second as well.
        reset = []
        original = gl.LineReader.reset
        self.addCleanup(setattr, gl.LineReader, "reset", original)
        gl.LineReader.reset = lambda reader: (reset.append(True), original(reader))[1]
        use_test_tags(self)
        direct = TimedPort([b"", b"", b"", b"", b"R,0,refused,tq1,error no link to primary\n"])
        self.assertEqual(gl.exchange(direct, "p status", clock=direct.clock),
                         ("error", "error no link to primary"))
        self.assertEqual(reset, [True])

    def test_local_command_finishes_after_quiet(self):
        clock = FakeClock()
        runner = gl.CommandRunner(clock, gl.ReplyCollector())
        done = []
        runner.submit(gl.Command("status", lambda status, text: done.append((status, text))))
        self.assertEqual(runner.next_to_send().text, "status")
        clock.now += 0.2
        self.assertTrue(runner.plain_line("state=off"))
        clock.now += 0.9
        runner.tick()
        self.assertEqual(done, [])
        clock.now += 0.2
        runner.tick()
        self.assertEqual(done, [("ok", "state=off\n")])



class Harness:
    """A runner and collector fed lines through route_line, with a fake clock and known tags."""

    def __init__(self):
        gl.TAGS = gl.TagSource("tq")
        self.clock = FakeClock()
        self.collector = gl.ReplyCollector()
        self.runner = gl.CommandRunner(self.clock, self.collector)
        self.done = {}
        self.commands = {}

    def send(self, text: str) -> None:
        command = gl.Command(text, lambda status, reply: self.done.setdefault(text, (status, reply)))
        self.commands[text] = command
        self.runner.submit(command)
        self.runner.next_to_send()

    def start(self) -> None:
        self.runner.next_to_send()

    def tag(self, text: str) -> str:
        return self.commands[text].link_tag

    def accept(self, text: str, number: int) -> list[str]:
        return self.lines(f"R,{number},sent,{self.tag(text)}")

    def lines(self, *lines: str) -> list[str]:
        return [gl.route_line(line, self.collector, self.runner) for line in lines]

    def frame(self, number: int, text: str) -> list[str]:
        return self.lines(f"R,{number},begin", *text.splitlines(), framed_end(number, text))

    def wait(self, seconds: float) -> None:
        self.clock.now += seconds
        self.runner.tick()


class FrameMatchingTests(unittest.TestCase):
    def setUp(self):
        self.addCleanup(setattr, gl, "TAGS", gl.TAGS)

    def test_wire_form_is_tagged(self):
        h = Harness()
        h.send("p detect gate 5 600")
        self.assertEqual(h.commands["p detect gate 5 600"].wire, "p:tq1 detect gate 5 600")
        h.send("status")
        self.assertEqual(h.commands["status"].wire, "status")

    def test_stray_frame_never_credited(self):
        h = Harness()
        h.send("p status")
        h.accept("p status", 7)
        h.wait(35.1)  # command 7 gives up without its frame
        self.assertEqual(h.done["p status"][0], "error")
        h.send("p detect show")
        h.accept("p detect show", 8)
        self.assertEqual(h.frame(7, "state=off\n"), ["reply"] * 3)  # 7's late frame
        self.assertNotIn("p detect show", h.done)
        self.assertEqual(h.runner.stray_frames, 1)
        h.frame(8, "source=saved\n")
        self.assertEqual(h.done["p detect show"], ("ok", "source=saved\n"))

    def test_late_sent_does_not_bind_next_command(self):
        h = Harness()
        h.send("p status")
        h.wait(3.1)  # no sent in time
        self.assertEqual(h.done["p status"], ("error", "error no response from the secondary (the command may still have been sent)"))
        h.send("p off")  # written before A's late lines are read
        h.lines(f"R,4,sent,{h.tag('p status')}")  # A's late acceptance
        h.frame(4, "primary_state=on\nok\n")  # A's reply
        self.assertNotIn("p off", h.done)
        h.lines(f"R,0,refused,{h.tag('p off')},error primary command in progress")
        self.assertEqual(h.done["p off"], ("error", "error primary command in progress"))
        self.assertEqual(h.runner.stray_frames, 2)

    def test_untagged_sent_is_stray(self):
        h = Harness()
        h.send("p status")
        self.assertEqual(h.lines("R,3,sent", "R,0,error,error no link to primary"), ["reply", "reply"])
        self.assertNotIn("p status", h.done)
        self.assertIsNone(h.commands["p status"].number)
        self.assertEqual(h.runner.stray_frames, 2)
        h.accept("p status", 4)
        h.frame(4, "x\n")
        self.assertEqual(h.done["p status"], ("ok", "x\n"))

    def test_refused_with_tag_ends_command(self):
        h = Harness()
        h.send("p status")
        h.lines(f"R,0,refused,{h.tag('p status')},error no link to primary")
        self.assertEqual(h.done["p status"], ("error", "error no link to primary"))

    def test_refused_with_other_tag_ignored(self):
        h = Harness()
        h.send("p status")
        h.lines("R,0,refused,zz9,error no link to primary", "R,5,sent,zz9")
        self.assertNotIn("p status", h.done)
        self.assertEqual(h.runner.stray_frames, 2)

    def test_frame_with_no_command_waiting_discarded(self):
        h = Harness()
        self.assertEqual(h.frame(4, "leftover\n"), ["reply"] * 3)
        self.assertEqual(h.lines("R,0,error,error no link to primary", "R,9,sent,tq1", "R,9,error,error x",
                                 "R,0,refused,tq1,error x"), ["reply"] * 4)
        self.assertEqual(h.runner.stray_frames, 5)
        h.send("status")
        self.assertEqual(h.lines("state=off"), ["reply"])
        h.wait(1.1)
        self.assertEqual(h.done["status"], ("ok", "state=off\n"))

    def test_missing_end_then_next_command(self):
        h = Harness()
        h.send("p a")
        h.accept("p a", 1)
        h.lines("R,1,begin", "part of a")  # its end never arrives
        h.wait(35.1)
        self.assertEqual(h.done["p a"][0], "error")
        self.assertFalse(h.collector.is_open)
        h.send("p b")  # held while the rest of A's frame would be skipped
        self.assertIsNone(h.runner.current)
        h.wait(2.1)
        h.start()  # A's end is judged lost
        h.accept("p b", 2)
        h.frame(2, "b\n")
        self.assertEqual(h.done["p b"], ("ok", "b\n"))
        h.send("p c")
        h.accept("p c", 3)
        h.frame(2, "b again\n")  # a repeat of an old frame is not C's
        self.assertNotIn("p c", h.done)
        h.frame(3, "c\n")
        self.assertEqual(h.done["p c"], ("ok", "c\n"))

    def test_plain_error_line_does_not_end_command(self):
        h = Harness()
        h.send("p status")
        h.accept("p status", 7)
        self.assertEqual(h.lines("error radar rejected the command or did not reply"), ["plain"])
        self.assertNotIn("p status", h.done)
        h.frame(7, "state=off\n")
        self.assertEqual(h.done["p status"], ("ok", "state=off\n"))

    def test_content_error_line_does_not_end_command(self):
        h = Harness()
        h.send("p radar read")
        h.accept("p radar read", 2)
        h.lines("R,2,begin", "error radar busy")
        self.assertNotIn("p radar read", h.done)
        h.lines(framed_end(2, "error radar busy\n"))
        self.assertEqual(h.done["p radar read"], ("ok", "error radar busy\n"))

    def test_no_sent_within_3s_is_error(self):
        h = Harness()
        h.send("p status")
        h.wait(2.9)
        self.assertNotIn("p status", h.done)
        h.wait(0.2)
        self.assertEqual(h.done["p status"], ("error", "error no response from the secondary (the command may still have been sent)"))
        h.accept("p status", 1)
        self.assertEqual(h.runner.stray_frames, 1)

    def test_p_limit_counts_from_sent(self):
        h = Harness()
        h.send("p status")
        h.wait(2.0)
        h.accept("p status", 1)
        h.wait(34.9)
        self.assertNotIn("p status", h.done)
        h.wait(0.2)
        self.assertEqual(h.done["p status"][0], "error")

    def test_reset_mid_stray_frame_skips_remainder(self):
        h = Harness()
        h.send("p status")
        h.accept("p status", 1)
        h.lines("R,9,begin", "primary line 1")  # a stray frame is arriving when A times out
        h.wait(35.1)
        h.send("status")  # held: the stray frame's remainder must not become its reply
        self.assertIsNone(h.runner.current)
        self.assertEqual(h.lines("primary line 2", "primary line 3"), ["reply", "reply"])
        h.lines("R,9,end,999,0000")
        h.start()
        self.assertEqual(h.runner.current.text, "status")
        h.lines("secondary status a")
        h.wait(1.1)
        self.assertEqual(h.done["status"], ("ok", "secondary status a\n"))

    def test_own_frame_open_at_timeout_is_skipped(self):
        h = Harness()
        h.send("p status")
        h.accept("p status", 1)
        h.lines("R,1,begin", "state=off")
        h.wait(35.1)  # the limit lands mid-frame
        self.assertEqual(h.done["p status"][0], "error")
        self.assertEqual(h.lines("frames=3", "the rest of it"), ["reply", "reply"])  # skipped, not plain
        h.lines(framed_end(1, "state=off\nframes=3\nthe rest of it\n"))
        self.assertEqual(h.runner.stray_frames, 0)
        self.assertFalse(h.collector.busy)

    def test_timeout_resets_collector(self):
        # A frame whose end is lost holds the next command for at most 2 s, then lines are plain again.
        h = Harness()
        h.send("p status")
        h.accept("p status", 1)
        h.lines("R,1,begin", "state=off")
        h.wait(35.1)
        h.send("status")
        self.assertIsNone(h.runner.current)
        h.wait(2.1)
        h.start()
        self.assertEqual(h.runner.current.text, "status")
        self.assertEqual(h.lines("state=bright"), ["reply"])
        h.wait(1.1)
        self.assertEqual(h.done["status"], ("ok", "state=bright\n"))

    def test_reply_capped_at_4096(self):
        collector = gl.ReplyCollector()
        collector.feed("R,5,begin")
        results = [collector.feed("x" * 100) for _ in range(41)]  # 41 * 101 bytes > 4096
        self.assertEqual([r for r in results if r], [("error", "reply too long")])
        self.assertIsNone(results[39])
        self.assertEqual(collector.number, 5)
        self.assertTrue(collector.claims("more of the long reply"))
        self.assertIsNone(collector.feed("more of the long reply"))
        self.assertIsNone(collector.feed("R,5,end,5000,0000"))
        self.assertFalse(collector.claims("link up"))

    def test_bare_p_is_local(self):
        Harness()
        self.assertFalse(gl.Command("p", print).forwarded)
        self.assertTrue(gl.Command("p status", print).forwarded)
        h = Harness()
        h.send("p")
        self.assertEqual(h.commands["p"].wire, "p")
        self.assertEqual(h.lines("commands: status radar detect p <primary command>"), ["reply"])
        h.wait(1.1)
        self.assertEqual(h.done["p"], ("ok", "commands: status radar detect p <primary command>\n"))

    def test_tag_shape_and_rollover(self):
        prefixes = iter(["aaaaa", "aaaaa", "bbbbb", "ccccc"])
        source = gl.TagSource(random_prefix=lambda: next(prefixes))
        tags = [source.next() for _ in range(50000)]  # 46655 per prefix, so this spans a change
        self.assertEqual(len(set(tags)), len(tags))
        self.assertTrue(all(re.fullmatch(r"[0-9a-z]{6,8}", tag) for tag in tags))
        self.assertEqual(tags[0], "aaaaa1")
        self.assertEqual(tags[46654], "aaaaazzz")
        self.assertEqual(tags[46655], "bbbbb1")  # the repeated "aaaaa" draw was skipped
        random_source = gl.TagSource()
        self.assertTrue(re.fullmatch(r"[0-9a-z]{5}", random_source.prefix))
        commands = [gl.Command("p status", print) for _ in range(3)]
        self.assertEqual(len({command.link_tag for command in commands}), 3)
        self.assertTrue(all(len(command.link_tag) <= 8 for command in commands))

    def test_tail_after_hold_release_fails_command(self):
        h = Harness()
        h.lines("R,9,begin", "stray line 1")
        h.send("status")
        self.assertIsNone(h.runner.current)  # held by the open frame
        h.wait(2.1)
        h.start()  # released: the frame's end is judged lost
        self.assertEqual(h.runner.current.text, "status")
        h.lines("stray line 2", "R,9,end,999,0000")
        h.wait(1.1)  # past the quiet rule, so an undetected tail would show as ok
        self.assertNotEqual(h.done["status"][0], "ok")
        self.assertEqual(h.done["status"],
                         ("error", "error output from an earlier reply arrived during this command"))

    def test_tail_fails_only_the_command_started_by_release(self):
        h = Harness()
        h.lines("R,9,begin", "stray line 1")
        h.send("status")
        h.wait(2.1)
        h.start()  # released for "status"
        h.lines("state=off")
        h.wait(1.1)
        self.assertEqual(h.done["status"], ("ok", "state=off\n"))
        h.send("help")  # started normally, nothing to release
        self.assertEqual(h.runner.current.text, "help")
        h.lines("R,9,end,999,0000")  # the released frame's end, late
        h.lines("commands: status")
        h.wait(1.1)
        self.assertEqual(h.done["help"], ("ok", "commands: status\n"))
        self.assertEqual(h.runner.stray_frames, 1)

    def test_sent_with_number_0_does_not_bind(self):
        h = Harness()
        h.send("p status")
        h.lines(f"R,0,sent,{h.tag('p status')}", "R,0,error,error no link to primary")
        self.assertIsNone(h.commands["p status"].number)
        self.assertNotIn("p status", h.done)
        h.accept("p status", 4)
        h.frame(4, "x\n")
        self.assertEqual(h.done["p status"], ("ok", "x\n"))
        self.assertEqual(h.runner.stray_frames, 2)

    def test_hold_clock_restarts_on_content(self):
        h = Harness()
        h.lines("R,9,begin", "line 1")
        h.send("status")
        self.assertIsNone(h.runner.current)
        h.clock.now += 1.5
        h.lines("line 2")  # still arriving
        h.clock.now += 1.5  # 3 s since the hold began, 1.5 s since the last content
        h.start()
        self.assertIsNone(h.runner.current)
        h.clock.now += 0.6
        h.start()
        self.assertEqual(h.runner.current.text, "status")

    def test_held_since_cleared_between_frames(self):
        h = Harness()
        h.lines("R,4,begin", "a")
        h.send("status")  # held from now
        h.clock.now += 0.1
        h.lines("R,4,end,999,0000")  # frame 4 done: the hold ends
        h.clock.now += 0.1
        h.lines("R,5,begin", "b")  # back-to-back frame
        h.clock.now += 2.05  # 2.25 s after the first hold, 2.05 s after frame 5's last line
        h.start()
        self.assertIsNone(h.runner.current)  # frame 5's hold started now, not at frame 4
        h.clock.now += 2.1
        h.start()
        self.assertEqual(h.runner.current.text, "status")

class SendTests(unittest.TestCase):
    def test_forwarded_command_over_80_refused(self):
        self.assertEqual(gl.validate_command("p " + "x" * 80), "p " + "x" * 80)
        for text in ("p " + "x" * 81, "p ", "p    ", "p caf\u00e9", "p a\tb"):
            with self.assertRaises(ValueError):
                gl.validate_command(text)
        with self.assertRaisesRegex(ValueError, "at most 80"):
            gl.validate_command("p " + "x" * 89)
        self.assertEqual(gl.validate_command("x" * 90), "x" * 90)
        with self.assertRaisesRegex(ValueError, "at most 90"):
            gl.validate_command("x" * 91)

    def test_user_supplied_tag_rejected(self):
        for text in ("p:ab12 status", "p:x detect show", "p: status"):
            with self.assertRaisesRegex(ValueError, "adds its own"):
                gl.validate_command(text)
        self.assertEqual(gl.validate_command("p status"), "p status")

    def test_send_rejects_newline(self):
        for text in ("status\nreset", "status\r", "p detect show\n", "", "   ", "café", "a\x00b"):
            with self.assertRaises(ValueError):
                gl.validate_command(text)
        self.assertEqual(gl.validate_command("p detect gate 5 600"), "p detect gate 5 600")

    def test_socket_round_trip(self):
        import queue
        with tempfile.TemporaryDirectory() as name:
            path = Path(name) / "control.sock"
            requests = queue.Queue()
            server = gl.ControlServer(path, requests)
            try:
                result = []

                def client(text):
                    result.append(gl.send_via_socket(path, text, timeout=5))

                import threading
                thread = threading.Thread(target=client, args=("p status",))
                thread.start()
                text, reply = requests.get(timeout=5)
                self.assertEqual(text, "p status")
                reply("ok", "state=off\n")
                thread.join(5)
                self.assertEqual(result, [("ok", "state=off\n")])

                thread = threading.Thread(target=client, args=("p status",))
                thread.start()
                requests.get(timeout=5)[1]("error", "error no reply from primary")
                thread.join(5)
                self.assertEqual(result[1], ("error", "error no reply from primary"))
            finally:
                server.close()
            self.assertFalse(path.exists())

    def test_direct_exchange(self):
        use_test_tags(self)
        reply = "detect ok\n"
        port = TimedPort([b"", b"", b"", b"", (README_OFF + "\nR,2,sent,tq1\nR,2,begin\ndetect ok\n" +
                                               framed_end(2, reply) + "\n").encode()])
        self.assertEqual(gl.exchange(port, "p detect gate 5 600", clock=port.clock), ("ok", reply))
        self.assertEqual(port.written, b"p:tq1 detect gate 5 600\n")

    def test_direct_mode_discards_held_output(self):
        use_test_tags(self)
        held = ("R,7,sent\nR,7,begin\nstate=off\n" + framed_end(7, "state=off\n") +
                "\nR,0,refused,tq1,error x\nlink up\n").encode()
        port = TimedPort([held, b"", b"", b"", b"", b"R,8,sent,tq1\n",
                          ("R,8,begin\ndetect ok\n" + framed_end(8, "detect ok\n") + "\n").encode()])
        self.assertEqual(gl.exchange(port, "p detect show", clock=port.clock), ("ok", "detect ok\n"))
        self.assertEqual(port.reads_before_write, 4)  # 4 reads of 0.3 s pass the 1 s discard
        self.assertGreaterEqual(port.clock.now - 1000.0, 1.0)

    def run_send_direct(self, port: TimedPort, text: str):
        """Runs `send` in direct mode on a fake port; returns (exit status, stdout, stderr)."""
        import contextlib
        import io
        import types

        class Lock:
            def __enter__(self):
                return self

            def __exit__(self, *exc):
                return False

        original = gl.exchange
        for name, value in (("_lock", lambda directory: Lock()), ("SerialPort", lambda name: port),
                            ("choose_port", lambda *args, **kwargs: "/dev/fake"),
                            ("exchange", lambda p, t: original(p, t, clock=port.clock))):
            self.addCleanup(setattr, gl, name, getattr(gl, name))
            setattr(gl, name, value)
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = gl.run_send(types.SimpleNamespace(command=text, port=None))
        return code, out.getvalue(), err.getvalue()

    def test_send_exits_1_for_forwarded_error_reply(self):
        use_test_tags(self)
        reply = "error unknown command; commands: status cancel off resume radar detect remote 0..9\n"
        port = TimedPort([b"", b"", b"", b"",
                          ("R,3,sent,tq1\nR,3,begin\n" + reply + framed_end(3, reply) + "\n").encode()])
        code, out, _ = self.run_send_direct(port, "p bogus")
        self.assertEqual(code, 1)
        self.assertEqual(out, reply)  # the text is still printed
        self.assertEqual(port.written, b"p:tq1 bogus\n")

    def test_send_exits_0_for_forwarded_good_reply(self):
        use_test_tags(self)
        reply = "role=primary\nstate=off\n"
        port = TimedPort([b"", b"", b"", b"",
                          ("R,4,sent,tq1\nR,4,begin\n" + reply + framed_end(4, reply) + "\n").encode()])
        code, out, _ = self.run_send_direct(port, "p status")
        self.assertEqual((code, out), (0, reply))

    def test_send_no_response_message(self):
        use_test_tags(self)
        port = TimedPort([])
        code, out, err = self.run_send_direct(port, "p status")
        self.assertEqual(code, 1)
        self.assertEqual(err.strip(), "error no response from the secondary (the command may still have been sent)")

    def test_choose_port(self):
        self.assertEqual(gl.choose_port("/dev/x", {"GARAGE_LINK_PORT": "/dev/y"}, lambda: []), "/dev/x")
        self.assertEqual(gl.choose_port(None, {"GARAGE_LINK_PORT": "/dev/y"}, lambda: []), "/dev/y")
        self.assertEqual(gl.choose_port(None, {}, lambda: ["/dev/cu.usbmodem1"]), "/dev/cu.usbmodem1")
        with self.assertRaisesRegex(ValueError, "--port"):
            gl.choose_port(None, {}, lambda: ["/dev/cu.usbmodem1", "/dev/cu.usbmodem2"])
        with self.assertRaisesRegex(ValueError, "usbmodem2"):
            gl.choose_port(None, {}, lambda: ["/dev/cu.usbmodem1", "/dev/cu.usbmodem2"])
        with self.assertRaisesRegex(ValueError, "--port"):
            gl.choose_port(None, {}, lambda: [])


if __name__ == "__main__":
    unittest.main()
