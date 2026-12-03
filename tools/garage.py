#!/usr/bin/env python3
"""Provision the TTGO, record its readings, and queue radar commands."""
import argparse
from collections import Counter
import csv
import datetime as dt
import fcntl
import getpass
import hmac
import ipaddress
import json
import os
from pathlib import Path
import re
import secrets
import shlex
import ssl
import subprocess
import sys
import tempfile
import time
from http.server import BaseHTTPRequestHandler, HTTPServer

ROOT = Path(__file__).resolve().parents[1]
STATE = ROOT / ".garage"
HEADER = ["received_utc", "boot_id", "sequence", "device_epoch_ms", "elapsed_ms",
          "event", "present", "range_cm", "detections", "uart"] + [f"g{n}" for n in range(16)]
PORT = 8443
ID = re.compile(r"[0-9a-f]{32}\Z")
BOOT_ID = re.compile(r"[0-9a-f]{16}\Z")
EVENTS = {"sample", "detected", "cleared", "link_up", "link_lost", "reset", "config"}


def utc_now():
    return dt.datetime.now(dt.timezone.utc).isoformat(timespec="milliseconds")


def write_json(path, value):
    with tempfile.NamedTemporaryFile("w", dir=path.parent, delete=False) as output:
        temporary = Path(output.name)
        try:
            json.dump(value, output, indent=2)
            output.write("\n")
            output.flush()
            temporary.replace(path)
        finally:
            temporary.unlink(missing_ok=True)


def read_json(path):
    return json.loads(path.read_text())


def verify_action(words):
    if words in (["read"], ["reset-count"], ["mode", "simple"], ["mode", "energy"]):
        return " ".join(words)
    message = "Use read, mode energy, mode simple, window MIN MAX HOLD_S, gate N MOVE STILL, or reset-count"
    if len(words) != 4 or words[0] not in {"window", "gate"} or any(
            not re.fullmatch(r"[0-9]{1,10}", word) for word in words[1:]):
        raise ValueError(message)
    first, second, third = map(int, words[1:])
    if words[0] == "window" and not 0 <= first < second <= 15:
        raise ValueError("Window requires 0 <= MIN < MAX <= 15")
    if words[0] == "window" and third > 65535:
        raise ValueError("HOLD_S must be in the range 0..65535")
    if words[0] == "gate" and (first > 15 or max(second, third) > 4294967295):
        raise ValueError("Gate must be 0..15 and thresholds must fit unsigned 32-bit values")
    return f"{words[0]} {first} {second} {third}"


def configure_relay(address):
    path = STATE / "relay.json"
    if path.exists():
        config = read_json(path)
        if address and address != config["address"]:
            raise ValueError("This relay certificate is for " + config["address"] +
                             ". Reuse that LAN IP or archive .garage and provision a new relay.")
        return config
    if not address:
        local = subprocess.run(["ipconfig", "getifaddr", "en0"], capture_output=True, text=True)
        suggested = local.stdout.strip()
        address = input(f"Mac LAN IPv4 address [{suggested}]: ").strip() or suggested
    parsed = ipaddress.IPv4Address(address)
    if parsed.is_unspecified or parsed.is_loopback or parsed.is_multicast or parsed.is_link_local:
        raise ValueError("Enter the Mac's reachable LAN IPv4 address")
    if not parsed.is_private:
        raise ValueError("Use a private LAN address for the relay")
    config = {"address": str(parsed), "token": secrets.token_hex(32)}
    with tempfile.TemporaryDirectory(dir=STATE) as work:
        key, cert = Path(work) / "key.pem", Path(work) / "cert.pem"
        subprocess.run([
            "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-sha256",
            "-days", "825", "-subj", f"/CN={parsed}",
            "-addext", f"subjectAltName=IP:{parsed},DNS:{parsed}",
            "-keyout", str(key), "-out", str(cert),
        ], check=True, capture_output=True)
        key.chmod(0o600)
        key.replace(STATE / "key.pem")
        cert.replace(STATE / "cert.pem")
    write_json(path, config)
    return config


def provision(args):
    try:
        import serial
        from serial.tools.list_ports import comports
    except ImportError:
        pio_python = Path.home() / ".platformio/penv/bin/python"
        if pio_python.exists() and Path(sys.executable) != pio_python:
            os.execv(str(pio_python), [str(pio_python), __file__, *sys.argv[1:]])
        raise ValueError("Run provisioning with a Python installation containing pyserial")
    port = args.port
    if not port:
        devices = [item.device for item in comports() if item.vid == 0x10C4 and item.pid == 0xEA60]
        if len(devices) != 1:
            raise ValueError("Select the TTGO USB serial device with --port")
        port = devices[0]

    config = configure_relay(args.address)
    ssid = input("2.4 GHz Wi-Fi network name: ")
    password = getpass.getpass("Wi-Fi password: ")
    if not 1 <= len(ssid.encode()) <= 32 or len(password.encode()) > 64:
        raise ValueError("Wi-Fi name or password length is invalid")
    data = {"ssid": ssid, "password": password, "token": config["token"],
            "ca": (STATE / "cert.pem").read_text(),
            "url": f"https://{config['address']}:{PORT}/exchange"}
    line = ("PROVISION " + json.dumps(data, ensure_ascii=False) + "\n").encode()
    if len(line) > 4096:
        raise ValueError("Provisioning payload exceeds the device limit")

    with serial.Serial(port=None, baudrate=115200, timeout=0.5, write_timeout=3) as device:
        device.port = port
        device.dtr = False
        device.rts = False
        device.open()
        time.sleep(0.5)
        device.write(b"\n" + line)
        device.flush()
        until = time.monotonic() + 8
        while time.monotonic() < until:
            reply = device.readline().strip()
            if reply == b"PROVISION OK":
                print("Wi-Fi settings saved. The TTGO is restarting.")
                return
            if reply == b"PROVISION ERROR":
                raise ValueError("The TTGO rejected the provisioning settings")
    raise ValueError("The TTGO did not answer. Flash the new firmware and close any serial monitor.")


class Collector:
    def __init__(self, directory):
        self.directory = directory
        self.log = directory / "readings.csv"
        self.commands = directory / "commands"
        self.results = directory / "results"
        self.commands.mkdir(exist_ok=True)
        self.results.mkdir(exist_ok=True)
        self.watermarks = {}
        self.latest = None
        if self.log.exists():
            with self.log.open(newline="") as source:
                for row in csv.reader(source):
                    if len(row) == len(HEADER) and BOOT_ID.fullmatch(row[1]) and row[2].isdigit():
                        self.watermarks[row[1]] = max(self.watermarks.get(row[1], 0), int(row[2]))
                        self.latest = row

    def exchange(self, payload):
        now = utc_now()
        rows, result = [], None
        for line in payload.splitlines():
            if line.startswith("result "):
                _, _, tail = line.partition(" ")
                identifier, _, message = tail.partition(" ")
                if (result or not ID.fullmatch(identifier) or not message.startswith(("ok ", "error "))
                        or len(message) > 599):
                    raise ValueError("Malformed radar result")
                result = identifier, message
                continue

            row = line.split(",")
            if (len(row) != len(HEADER) - 1 or not BOOT_ID.fullmatch(row[0]) or
                    any(not row[i].isdigit() for i in (1, 2, 3, 7)) or
                    row[4] not in EVENTS or row[5] not in ("", "0", "1") or
                    (row[6] and not row[6].isdigit()) or row[8] not in ("", "OT1", "OT2") or
                    any(value and not value.isdigit() for value in row[9:])):
                raise ValueError("Malformed reading")
            rows.append([now, *row])

        updates = {}
        fresh = []
        for row in rows:
            boot, sequence = row[1], int(row[2])
            if sequence > updates.get(boot, self.watermarks.get(boot, 0)):
                fresh.append(row)
                updates[boot] = sequence
        if fresh:
            with self.log.open("a", newline="") as output:
                writer = csv.writer(output)
                if output.tell() == 0:
                    writer.writerow(HEADER)
                writer.writerows(fresh)
            self.watermarks.update(updates)
            self.latest = fresh[-1]

        if result:
            identifier, message = result
            pending = self.commands / f"{identifier}.json"
            result_file = self.results / pending.name
            if pending.exists() and not result_file.exists():
                write_json(result_file, {**read_json(pending), "completed_utc": now, "result": message})

        write_json(self.directory / "status.json", {
            "last_contact_utc": now,
            "latest": dict(zip(HEADER, self.latest)) if self.latest else None,
        })
        outstanding = sorted(self.commands.glob("*.json"), key=lambda path: path.stat().st_mtime_ns)
        for command in outstanding:
            if not (self.results / command.name).exists():
                request = read_json(command)
                return f"{command.stem} {verify_action(shlex.split(request['action']))}\n"
        return ""


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def setup(self):
        self.request.settimeout(6)
        super().setup()

    def log_message(self, fmt, *args):
        if args and (len(args) < 2 or args[1] != "200"):
            super().log_message(fmt, *args)

    def respond(self, status, body):
        data = body.encode()
        self.send_response(status)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        if status != 200:
            self.send_header("Connection", "close")
            self.close_connection = True
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        if self.path != "/exchange":
            self.respond(404, "Unknown endpoint")
            return
        expected = self.server.authorization
        supplied = self.headers.get("Authorization", "").encode()
        if not hmac.compare_digest(supplied, expected):
            self.respond(401, "Authorization required")
            return
        try:
            length = int(self.headers.get("Content-Length", "-1"))
            if not 0 <= length <= 4096:
                raise ValueError("Invalid body length")
            body = self.rfile.read(length)
            if len(body) != length:
                raise ValueError("Incomplete request")
            reply = self.server.collector.exchange(body.decode("ascii"))
        except (ValueError, UnicodeError) as error:
            self.respond(400, str(error))
            return
        self.respond(200, reply)


class RelayServer(HTTPServer):
    def __init__(self, config, collector, tls_context):
        super().__init__((config["address"], PORT), Handler)
        self.authorization = ("Bearer " + config["token"]).encode()
        self.collector = collector
        self.tls_context = tls_context

    def get_request(self):
        connection, address = super().get_request()
        connection.settimeout(6)
        try:
            return self.tls_context.wrap_socket(connection, server_side=True), address
        except OSError:
            connection.close()
            raise


def serve(_):
    config = read_json(STATE / "relay.json")
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(STATE / "cert.pem", STATE / "key.pem")
    with (STATE / "relay.lock").open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise ValueError("A relay is already running for this workspace") from None
        collector = Collector(STATE)
        with RelayServer(config, collector, context) as server:
            print(f"Garage relay listening on {config['address']}:{PORT}", flush=True)
            print(f"Recording to {collector.log}. Stop with Control-C.", flush=True)
            server.serve_forever()


def command(args):
    action = verify_action(args.action)
    directory = STATE / "commands"
    directory.mkdir(exist_ok=True)
    identifier = secrets.token_hex(16)
    write_json(directory / f"{identifier}.json", {
        "id": identifier, "action": action, "queued_utc": utc_now(),
    })
    print(f"{identifier} queued: {action}")
    print(f"Result: {STATE / 'results' / (identifier + '.json')}")


def status(_):
    print((STATE / "status.json").read_text(), end="")
    results = sorted((STATE / "results").glob("*.json"), key=lambda path: path.stat().st_mtime_ns)
    if results:
        print("Latest command result:")
        print(results[-1].read_text(), end="")


def note(args):
    with (STATE / "notes.jsonl").open("a") as output:
        output.write(json.dumps({"utc": utc_now(), "note": " ".join(args.text)}) + "\n")


def summary(args):
    if args.hours <= 0:
        raise ValueError("--hours must be positive")
    cutoff = dt.datetime.now(dt.timezone.utc) - dt.timedelta(hours=args.hours)
    events, samples = Counter(), Counter()
    peaks = [None] * 16
    last_sequence = {}
    missing = 0
    first = last = None
    with (STATE / "readings.csv").open(newline="") as source:
        for row in csv.DictReader(source):
            if None in row.values():
                continue
            timestamp = dt.datetime.fromisoformat(row["received_utc"])
            if timestamp < cutoff:
                continue
            first = first or timestamp
            last = timestamp
            boot, sequence = row["boot_id"], int(row["sequence"])
            if boot in last_sequence:
                missing += max(0, sequence - last_sequence[boot] - 1)
            last_sequence[boot] = sequence
            events[row["event"]] += 1
            if row["event"] != "sample":
                continue
            state = {"0": "clear", "1": "present"}.get(row["present"], "no_radar_data")
            samples[state] += 1
            if state == "clear":
                for gate in range(16):
                    value = row[f"g{gate}"]
                    if value:
                        peaks[gate] = max(peaks[gate] or 0, int(value))
    print(json.dumps({
        "first_received_utc": first.isoformat() if first else None,
        "last_received_utc": last.isoformat() if last else None,
        "boots_observed": len(last_sequence),
        "missing_sequence_numbers": missing,
        "events": dict(events),
        "samples": dict(samples),
        "clear_sample_energy_max_by_gate": peaks,
    }, indent=2))


def main():
    os.umask(0o077)
    STATE.mkdir(exist_ok=True)
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(required=True)
    setup = sub.add_parser("provision")
    setup.add_argument("--port")
    setup.add_argument("--address")
    setup.set_defaults(run=provision)
    sub.add_parser("serve").set_defaults(run=serve)
    sub.add_parser("status").set_defaults(run=status)
    report = sub.add_parser("summary")
    report.add_argument("--hours", type=int, default=48)
    report.set_defaults(run=summary)
    annotation = sub.add_parser("note")
    annotation.add_argument("text", nargs="+")
    annotation.set_defaults(run=note)
    queued = sub.add_parser("command")
    queued.add_argument("action", nargs="+")
    queued.set_defaults(run=command)
    args = parser.parse_args()
    try:
        args.run(args)
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")
    except KeyboardInterrupt:
        parser.exit(130, "\n")


if __name__ == "__main__":
    main()
