# SPDX-License-Identifier: GPL-2.0-only
"""Check isolated conjugate-product operands in TRACE32 SIM. Decode only."""
import argparse
from itertools import permutations, product
from pathlib import Path
import re

from ceva_sim import simulate


def packet(current, previous, dst, second=None, *, accumulate=False):
    """Return one logical arithmetic packet plus the requested disassembly."""
    for reg in (current, previous, dst):
        if type(reg) is not int or not 0 <= reg < 12:
            raise ValueError("expected vi0..vi11")
    sources = (current << 15) | (previous << 8)
    inputs = f"vi{current}[0],vi{previous}[0]"
    if type(accumulate) is not bool:
        raise ValueError("accumulate must be boolean")
    if second is None and not accumulate:
        # Field reference: sparrow2-dsp-notes/docs/compiler.md
        bits = 0xD6A8001038E0 | ((sources | dst) << 16)
        text = f"VA.vmpyxp{{8op,conj}} {inputs},vi{dst}[0]"
    elif accumulate:
        if type(second) is not int or not 0 <= second < 4 or dst >= 4 or dst == second:
            raise ValueError("expected two distinct vo0..vo3")
        # In this form conjugation is in the extension, not the first word.
        bits = 0xD690000038E8 | ((sources | dst | (second << 2)) << 16)
        text = f"VA.vmacx{{8op,conj}} {inputs},vo{dst}[0],vo{second}[0]"
    else:
        if type(second) is not int or not 0 <= second < 12 or dst == second:
            raise ValueError("expected two distinct vi0..vi11")
        bits = 0xD6A000103860 | ((sources | dst) << 16) | second
        text = f"VA.vmpyx{{8op,conj}} {inputs},vi{dst}[0],vi{second}[0]"
    return bits.to_bytes(6, "big"), text


def cases():
    for a, b in product(range(12), repeat=2):
        for d in range(12):
            yield packet(a, b, d)
        for d, e in permutations(range(4), 2):
            yield packet(a, b, d, e, accumulate=True)
        for d, e in permutations(range(12), 2):
            yield packet(a, b, d, e)


def check_listing(batch, listing):
    rows = re.findall(r"^\s*P:([\dA-F]+) +\*([\dA-F]+) +(.+)$", listing, re.M)
    if len(rows) != len(batch)*2:
        raise ValueError(f"{len(rows)} rows, expected {len(batch)*2}")
    pc = 0x100
    for j, (raw, text) in enumerate(batch):
        for offset, code, name in [(0, raw.hex().upper(), text), (len(raw), "3CA0", "SQ.nop")]:
            expected = (f"{pc+offset:08X}", code, name)
            addr, value, decoded = rows[2*j + int(offset != 0)]
            actual = (addr, value, " ".join(decoded.partition(";")[0].split()))
            if actual != expected:
                raise ValueError((actual, expected))
        pc += len(raw) + 2


def verify_packets(root, tests):
    batch_size = 1152
    for i in range(0, len(tests), batch_size):
        batch = tests[i:i+batch_size]
        data = b"".join(raw + bytes.fromhex("3ca0") for raw, _ in batch)
        commands = []
        for j in range(0, len(data), 32):
            values = " ".join(f"0x{v:02x}" for v in data[j:j+32])
            commands.append(f"Data.Set P:0x{0x100+j:x} %Byte {values}")
        commands.append(f"WinPrint.Data.List P:0x100--0x{0x100+len(data)-2:x}")
        _, listing = simulate(root, "CEVA-XC4500", "\n".join(commands))
        check_listing(batch, listing)


def verify(root):
    tests = list(cases())
    verify_packets(root, tests)
    print(f"{len(tests)} conjugate product encodings matched (decode only)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("system", type=Path, help="TRACE32 files directory on macOS")
    verify(parser.parse_args().system.resolve(strict=True))
