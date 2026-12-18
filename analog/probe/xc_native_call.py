# SPDX-License-Identifier: GPL-2.0-only
"""Standalone offline leaf candidate. No firmware, launcher or target ABI assumed."""
import argparse
from pathlib import Path

from xc_native_loop import chunk, model
from xc_native_phase import verify
from xc_pipeline import encoded, Step

ENTRY = [
    (bytes.fromhex(code), f"LS0.vlddw{{8dw}} (r3)+#0x20,vi{reg}[0]")
    for code, reg in (("c74440183800", 0), ("c74d40183800", 6), ("c74dc0183800", 7))
]
EXIT = [
    encoded(Step("vand", (6, 6), (4,))),
    (bytes.fromhex("c7acc0203800"), "LS0.vstdw{8dw} vi4[0],(r4)+#0x20"),
    encoded(Step("vand", (7, 7), (8,))),
    (bytes.fromhex("c7ad40203800"), "LS0.vstdw{8dw} vi8[0],(r4)+#0x20"),
    (bytes.fromhex("3c1f"), "SQ.ret"),
]


def code(packets):
    return b"".join(raw for raw, _ in packets)


def leaf(plain=False, additional=False, unrolled=False):
    body, table = chunk(plain, additional, unrolled)
    if not unrolled:
        raw, name = body[0]
        op, _ = name.split(",")
        target = 0x100 + len(code(ENTRY)) + len(code(body)) - 2
        body[0] = raw, f"{op},0x{target:X}"
    return ENTRY + body + EXIT, table


def replay(data, pool, plain=False, additional=False, unrolled=False):
    if not data.startswith(code(ENTRY)) or not data.endswith(code(EXIT)):
        raise ValueError("invalid state transfers or return")
    return model(data[len(code(ENTRY)):-len(code(EXIT))], pool, plain, additional, unrolled)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--plain", action="store_true")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--additional", action="store_true")
    mode.add_argument("--unrolled", action="store_true")
    parser.add_argument("--verify", type=Path)
    args = parser.parse_args()
    flags = args.plain, args.additional, args.unrolled
    packets, table = leaf(*flags)
    if args.verify:
        verify(args.verify.resolve(strict=True), packets)
    data = code(packets)
    host = replay(data, table, *flags)
    args.directory.mkdir(parents=True, exist_ok=True)
    (args.directory / "leaf.packets").write_bytes(data)
    (args.directory / "selectors.le32").write_bytes(table)
    (args.directory / "leaf.c").write_text(host)
    print(f"{len(packets)} packets, {len(data)} bytes, host C replay")
