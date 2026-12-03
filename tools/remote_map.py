"""Decode bench captures into packets and summarize them as a button map.

The remote sends a stream of 64-bit codewords at 1 Mbit/s. Each codeword stands for one
nibble; the receiver's five-byte address is the first 40 bits of the codeword for 0. The
nibble values were assigned from the press counter, which steps through the codewords in
this order. Bytes are sent low nibble first. The packet is 13 bytes:

    80 03 80 03 | 06 | 30+group | EB | command | counter | checksum | 71 | check (2 bytes)

checksum = (30+group) + EB + command + counter, modulo 256. The check bytes are
CRC-16/KERMIT (polynomial 0x1021, reflected form 0x8408, initial value 0, no final XOR) over byte 4
through the 71, low byte first. Captures made with the
receiver's original 188-byte window stop one byte short of the end.
"""
import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
import statistics

ADDRESS_BITS = 40
ADDRESS = 0x4E22C32B40
CODEWORDS = (
    0x4E22C32B4067CB9A, 0x13CC0C1297B35573, 0x8B87D00A90BBCE68, 0x91C5E9CC09711458,
    0x9F80C5C50429DCB2, 0x289F00E74B1B2112, 0x070145359B2857E2, 0x3063F0AA55914948,
    0xD4AF84060E3B8B26, 0x80307B4E223A40BA, 0xC081D932855959CA, 0x14EB5044B627865C,
    0x8CC4900A34417E5E, 0x4C0D786D0E57100B, 0x2C62AA61B0CC0B7A, 0x32C29229F89118E2,
)
EXACT = {word: value for value, word in enumerate(CODEWORDS)}
SYMBOLS = 26  # 13 bytes; the transmission ends after them
MAX_BIT_ERRORS = 10  # Codewords differ from each other in at least 22 bits.
SLIPS = (0, 4, -1, 1, -2, 2, -3, 3, -4, -5, 5, -6, 6)


def decode_symbols(payload):
    """Return SYMBOLS nibble values (None where no codeword fits) from one captured body."""
    total = ADDRESS_BITS + len(payload) * 8
    stream = (ADDRESS << (len(payload) * 8)) | int.from_bytes(payload, "big")
    symbols, position = [], 0
    while len(symbols) < SYMBOLS and position + 64 <= total:
        window = (stream >> (total - position - 64)) & 0xFFFFFFFFFFFFFFFF
        value = EXACT.get(window)
        slip = 0
        if value is None:
            best = (MAX_BIT_ERRORS + 1, None, 0)
            for offset in SLIPS:
                start = position + offset
                if start < 0 or start + 64 > total:
                    continue
                window = (stream >> (total - start - 64)) & 0xFFFFFFFFFFFFFFFF
                for candidate, word in enumerate(CODEWORDS):
                    errors = bin(window ^ word).count("1")
                    if errors < best[0]:
                        best = (errors, candidate, offset)
            value, slip = best[1], best[2]
        symbols.append(value)
        position += 64 + slip
    return symbols + [None] * (SYMBOLS - len(symbols))


def vote(rows):
    """Majority value in each column; None where no value has a clear majority."""
    result = []
    for column in zip(*rows):
        known = Counter(value for value in column if value is not None)
        value, count = known.most_common(1)[0] if known else (None, 0)
        # Require a clear majority of at least three decodes; the last symbols are noisy.
        result.append(value if count >= 3 and count >= 0.6 * sum(known.values()) else None)
    return result


def crc16_kermit(data):
    crc = 0
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    return crc


def to_bytes(symbols):
    """Pair nibbles low-first into bytes; None when either nibble is unknown."""
    return [None if None in (low, high) else (high << 4) | low
            for low, high in zip(symbols[::2], symbols[1::2])]


def hexbyte(value):
    return "??" if value is None else f"{value:02X}"


def load(path):
    """Return one completed trial with relay timing and decoded frames, else None."""
    rows = [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()]
    if not rows or rows[-1]["source"] != "complete":
        return None
    trial = dict(rows[0]["message"], file=str(path), times=[], symbols=[], peak_dbm=None)
    for row in rows:
        message = row["message"]
        if not isinstance(message, str):
            continue
        if row["source"] == "uno" and message.startswith("ASSERT "):
            trial["assert_ns"] = row["host_ns"]
        elif row["source"] == "uno" and message.startswith("RELEASE "):
            trial["release_ns"] = row["host_ns"]
        elif row["source"] == "rx" and message.startswith("RF_FRAME "):
            fields = dict(token.split("=", 1) for token in message.split()[1:])
            trial["times"].append((row["host_ns"], int(fields["t_us"])))
            trial["symbols"].append(decode_symbols(bytes.fromhex(fields["payload"])))
        elif row["source"] == "rx" and message.startswith("RF2407 ") and "assert_ns" in trial:
            peak = dict(token.split("=", 1) for token in message.split()[1:])["peak_dbm"]
            if peak != "NA" and (trial["peak_dbm"] is None or int(peak) > trial["peak_dbm"]):
                trial["peak_dbm"] = int(peak)
    trial["packet"] = to_bytes(vote(trial["symbols"])) if trial["symbols"] else []
    # Distinct packets seen within the press, judged on the fields before the noisy tail.
    core = Counter(tuple(to_bytes(symbols)[4:10]) for symbols in trial["symbols"])
    trial["core_variants"] = sorted(
        (" ".join(map(hexbyte, key)), count) for key, count in core.items() if None not in key)
    packet = trial["packet"]
    trial["checksum_ok"] = (len(packet) >= 10 and None not in packet[5:10]
                            and sum(packet[5:9]) % 256 == packet[9])
    trial["crc_ok"] = (len(packet) >= 13 and None not in packet[4:13]
                       and crc16_kermit(packet[4:11]) == packet[11] | (packet[12] << 8))
    return trial


def summarize(trials):
    onsets = [(t["times"][0][0] - t["assert_ns"]) / 1e6 for t in trials if t["times"]]
    ends = [(t["times"][-1][0] - t["release_ns"]) / 1e6 for t in trials if t["times"]]
    counts = [len(t["times"]) for t in trials]
    packets = [t["packet"] for t in trials if t["packet"]]
    column = lambda index: sorted({hexbyte(p[index]) for p in packets})
    return dict(
        trials=len(trials), frames_min=min(counts), frames_max=max(counts),
        onset_ms=round(statistics.median(onsets)) if onsets else None,
        end_after_release_ms=round(statistics.median(ends)) if ends else None,
        peak_dbm=max((t["peak_dbm"] for t in trials if t["peak_dbm"] is not None), default=None),
        header=sorted({" ".join(map(hexbyte, p[:5])) for p in packets}),
        group_byte=column(5), type_byte=column(6), command=column(7),
        counters=[hexbyte(p[8]) for p in packets],
        checksum_ok=sum(t["checksum_ok"] for t in trials), crc_ok=sum(t["crc_ok"] for t in trials),
        byte10=column(10), tails=[" ".join(map(hexbyte, p[11:13])) for p in packets],
        changed_within_press=sum(len(t["core_variants"]) > 1 for t in trials),
        packets=[" ".join(map(hexbyte, p)) for p in packets],
        files=[t["file"] for t in trials],
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("session", type=Path)
    parser.add_argument("--json", type=Path, help="Also write the full map with per-trial packets and files")
    args = parser.parse_args()
    groups = defaultdict(list)
    incomplete = 0
    for path in sorted(args.session.glob("*/*.jsonl")):
        trial = load(path)
        if trial is None:
            incomplete += 1
            continue
        groups[(trial.get("block", path.parent.name), trial["button"], trial["duration_ms"], trial["group"])].append(trial)
    result = {}
    print("| Block | Button | ms | Group | Trials | Frames | Onset ms | End after release ms | Peak dBm "
          "| Group byte | Command | Counters | Checksum ok | Byte 10 | Check bytes | CRC ok | Changed in press |")
    print("|---|---|---:|---|---:|---|---:|---:|---:|---|---|---|---:|---|---|---:|---:|")
    for (block, button, duration, group), trials in groups.items():
        s = result[f"{block} {button} {duration} {group}"] = summarize(trials)
        frames = str(s["frames_min"]) if s["frames_min"] == s["frames_max"] else f"{s['frames_min']}-{s['frames_max']}"
        print(f"| {block} | {button} | {duration} | {group} | {s['trials']} | {frames} | {s['onset_ms']} | "
              f"{s['end_after_release_ms']} | {s['peak_dbm']} | {' '.join(s['group_byte'])} | "
              f"{' '.join(s['command'])} | {' '.join(s['counters'])} | {s['checksum_ok']}/{s['trials']} | "
              f"{' '.join(s['byte10'])} | {', '.join(s['tails'])} | {s['crc_ok']}/{s['trials']} | {s['changed_within_press']} |")
    if incomplete:
        print(f"\n{incomplete} incomplete trial file(s) were ignored.")
    if args.json:
        args.json.write_text(json.dumps(result, indent=1), encoding="utf-8")


if __name__ == "__main__":
    main()
