# SPDX-License-Identifier: GPL-2.0-only
"""Count what one 256-sample chunk costs: fetch lines, packets and transfers.

The counts come from the image. The times printed next to them are a model:
no interlocks, one packet per cycle, and a fixed stall for each external load.
"""
import argparse
from collections import Counter

from xc_native_call import code
from xc_native_join import join
from xc_native_reorder import reorder
from xc_native_schedule import schedule
from xc_packets import NOP, packets, transfer

BUDGET_US = 256/30.72
CACHE_BYTES = 32*1024   # N3 value of DCFG.CAC_SZE. Not read on V2 yet.


def count(data):
    header = next(pos for pos, raw in packets(data) if raw[0] == 0xd8)
    word = int.from_bytes(data[header:header+4], "big")
    start, end = header + 6, header + 2*((word >> 7) & 0x1fff)
    passes = (word & 127) + 1
    # The two packets after the endpoint run on every pass.
    slots = [pos for pos, _ in packets(data) if pos > end][:2]
    out = Counter(bytes=len(data), body=end + 2 - start)
    for pos, raw in packets(data):
        times = passes if start <= pos <= end or pos in slots else 1
        out["packets"] += times
        if raw == NOP:
            out["nops"] += times
        elif raw[0] == 0xc7:
            write, base, _, _ = transfer(raw)
            out["stores" if write else "table" if base == 1 else "loads"] += times
    lines = lambda size: (size + 15)//16
    out["cold_lines"] = lines(len(data))
    # Without a cache every pass fetches the body again.
    out["uncached_lines"] = (lines(len(data) - out["body"])
                             + passes*lines(out["body"]))
    return out


def model(counts, ghz, load_ns=0.0, line_ns=0.0, cached=True):
    """Microseconds per chunk once the code has been executed before."""
    external = counts["loads"] + counts["table"]
    fetch = 0 if cached else counts["uncached_lines"]
    return counts["packets"]/ghz/1e3 + external*load_ns/1e3 + fetch*line_ns/1e3


def images():
    raw = code(join(True)[0])
    padded, _ = schedule(raw)
    return {"padded": raw, "scheduled": padded, "reordered": reorder(raw)}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ghz", type=float, default=0.45,
                        help="packets per ns (0.45 measured on V2, 0.85 on N3)")
    parser.add_argument("--load-ns", type=float, default=150,
                        help="assumed stall of one external load (never measured)")
    args = parser.parse_args()
    print(f"budget {BUDGET_US:.2f} us per chunk at 30.72 Msps")
    for name, data in images().items():
        n = count(data)
        print(f"\n{name}: {n['bytes']} bytes, {n['cold_lines']} lines cold, "
              f"{n['uncached_lines']} lines per chunk without a cache")
        print(f"  packets {n['packets']} ({n['nops']} NOP), loads {n['loads']} data "
              f"+ {n['table']} table, stores {n['stores']}")
        print(f"  model: local data {model(n, args.ghz):.1f} us, external data "
              f"{model(n, args.ghz, args.load_ns):.1f} us, external data and no "
              f"cache {model(n, args.ghz, args.load_ns, 38, False):.1f} us")
