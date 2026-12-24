"""Verify an offline offset report against the exact Windows game file.

Reads PE metadata only. Never loads the executable or updates a runtime profile.
"""

import argparse
import hashlib
import json
from pathlib import Path
import struct


ROOT = Path(__file__).resolve().parents[1]


def require(condition, message):
    if not condition:
        raise ValueError(message)


class Image:
    def __init__(self, data):
        self.data = data
        pe, = struct.unpack_from("<I", data, 0x3C)
        signature, machine, count, optional_size = struct.unpack_from("<4sHH12xH", data, pe)
        require(signature == b"PE\0\0" and machine == 0x8664, "Expected an x64 PE file")
        opt = pe + 24
        magic, self.base = struct.unpack_from("<H22xQ", data, opt)
        require(magic == 0x20B and optional_size >= 144, "Missing PE32+ directory")
        # Section names repeat in the shipping image. Use only file-backed ranges.
        self.sections = [struct.unpack_from("<III", data, opt + optional_size + 40*i + 12)
                         for i in range(count)]
        directory, size = struct.unpack_from("<II", data, opt + 112 + 3*8)
        require(size > 0 and size % 12 == 0, "Invalid exception directory")
        self.entries = self.offset(directory, size)
        self.count = size // 12

    def offset(self, rva, size):
        for start, length, raw in self.sections:
            if start <= rva and rva + size <= start + length:
                pos = raw + rva - start
                if pos + size <= len(self.data):
                    return pos
        raise ValueError(f"No file-backed data at {rva:#x} (+{size:#x})")

    def unpack(self, fmt, rva):
        return struct.unpack_from(fmt, self.data, self.offset(rva, struct.calcsize(fmt)))

    def pointer(self, rva):
        return self.unpack("<Q", rva)[0] - self.base

    def check_property(self, key, row):
        prop = self.pointer(int(row["entry_rva"], 16))
        name = row.get("name", key).encode("ascii") + b"\0"
        pos = self.offset(self.pointer(prop), len(name))
        require(self.data[pos:pos + len(name)] == name, f"{key}: property name mismatch")
        kind, flags, count, value = self.unpack("<4I", prop + 0x18)
        require((kind, flags, count) == (int(row["kind"], 16), 0x45, 1),
                f"{key}: property descriptor mismatch")
        require(value == int(row["offset"], 16), f"{key}: observed {value:#x}")

    def entry(self, index):
        return struct.unpack_from("<3I", self.data, self.entries + index * 12)

    def function_size(self, rva):
        lo, hi = 0, self.count
        while lo < hi:
            mid = (lo + hi) // 2
            if self.entry(mid)[0] < rva:
                lo = mid + 1
            else:
                hi = mid
        require(lo < self.count and self.entry(lo)[0] == rva, f"No function at {rva:#x}")
        # UNW_FLAG_CHAININFO links fragments to an earlier RUNTIME_FUNCTION.
        # Contiguous entries alone do not establish that they belong together.
        seen = set()
        end = rva
        for i in range(lo, self.count):
            begin, stop, unwind = entry = self.entry(i)
            if begin != end:
                break
            header, codes = self.unpack("<BxB", unwind)
            if header & 0x20:
                parent = self.unpack("<3I", unwind + 4 + 4*((codes + 1)//2))
                require(parent in seen, f"Unrelated unwind chain at {begin:#x}")
            elif seen:
                break
            require(stop > begin, f"Invalid function range at {begin:#x}")
            seen.add(entry)
            end = stop
        return end - rva


def check(data, report):
    require(report["status"] == "offline_only", "Expected an offline report")
    digest = hashlib.sha256(data).hexdigest()
    require(digest == report["source_sha256"], f"Different game build (SHA-256 {digest})")
    image = Image(data)
    for section in ("reflected", "neighbors"):
        for key, row in report[section].items():
            image.check_property(key, row)
    functions = report["function_candidates"]
    for key, row in functions.items():
        size = image.function_size(int(row["rva"], 16))
        require(size == row["size"], f"{key}: observed function size {size}")
    slots = 0
    for table, row in report["vtable_candidates"].items():
        for offset, key in row["slots"].items():
            slot = int(row["rva"], 16) + int(offset, 16)
            require(image.pointer(slot) == int(functions[key]["rva"], 16),
                    f"{table}+{offset} ({slot:#x}) does not point to {key}")
            slots += 1
    return (f"{report['game_version']}: {len(report['reflected'])} fields, "
            f"{len(report['neighbors'])} neighboring fields, {slots} vtable slots, "
            f"{len(functions)} function ranges. No runtime or inferred offsets verified.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path, help="Local Client-Win64-Shipping.exe")
    parser.add_argument("--report", type=Path, default=ROOT / "docs/offsets/ww_4_0_0.json")
    args = parser.parse_args()
    try:
        print(check(args.game.read_bytes(), json.loads(args.report.read_bytes())))
    except (OSError, ValueError, KeyError, TypeError, struct.error) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
