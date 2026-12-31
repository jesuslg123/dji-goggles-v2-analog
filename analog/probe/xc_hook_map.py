#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Map the writable hook surfaces of XC4500 #1 (cp_X451a.bin, DIY mode).

Offline only: reads the decrypted DSP image and prints every address the
DDR-resident code of the second XC4500 dereferences through a pointer we can
write from Linux (DDR data) or from the R7 (DTCM via DATA_WRITE_REQ core!=0).
No firmware writes, no device access.
"""
import argparse
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ceva_img import blocks, logical

DDR_CODE_BASE = 0x11E00000
DDR_CODE_END = 0x11E048C0
FREE_WINDOW_START = 0x11E01000
FREE_WINDOW_END = 0x11E048C0
TASK_PTR_DTCM = 0x0000A968
IDLE_RUNNER_DDR = 0x11E0015E
CTX_SWITCH_PTCM = 0x00000CA8
MSG_MAILBOX_DDR = 0x11F8664C


def data_regions(buf):
    return [(addr, data) for mt, addr, data in blocks(buf) if mt == 2]


def ddr_code(buf):
    for mt, addr, data in blocks(buf):
        if mt == 1 and addr == DDR_CODE_BASE:
            return data
    raise SystemExit("DDR code region not found in image")


def last_real_code_offset(code):
    logical_code = logical(code, DDR_CODE_BASE)
    last = 0
    for i in range(0, len(logical_code), 16):
        if any(logical_code[i:i + 16]):
            last = i
    return last


def code_pointers_in_data(buf):
    hits = []
    for addr, data in data_regions(buf):
        for off in range(0, len(data) - 4, 4):
            w = struct.unpack_from("<I", data, off)[0]
            if DDR_CODE_BASE <= w < DDR_CODE_END:
                hits.append((addr + off, w))
    return hits


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    args = parser.parse_args()
    buf = args.image.read_bytes()

    code = ddr_code(buf)
    last = last_real_code_offset(code)
    free = FREE_WINDOW_END - max(last + 16, FREE_WINDOW_START)
    print(f"image: {args.image}")
    print(f"DDR code: real functions end at 0x{DDR_CODE_BASE + last:08X}")
    print(f"free executable window: 0x{FREE_WINDOW_START:08X}..0x{FREE_WINDOW_END:08X} ({free} bytes)")
    print(f"task block pointer: DTCM 0x{TASK_PTR_DTCM:08X} (Linux-readable 0xF900A968, filled at boot)")
    print(f"idle runner (indirect call): 0x{IDLE_RUNNER_DDR:08X}")
    print(f"context switch (0xA968 writer): PTCM 0x{CTX_SWITCH_PTCM:08X}")
    print(f"R7->DSP mailbox: 0x{MSG_MAILBOX_DDR:08X}")

    ptrs = code_pointers_in_data(buf)
    print(f"code pointers in DDR data: {len(ptrs)}")
    by_region = {}
    for addr, _ in ptrs:
        region = addr & ~0xFFF
        by_region[region] = by_region.get(region, 0) + 1
    for region, count in sorted(by_region.items()):
        print(f"  0x{region:08X}..: {count} pointers")
    print("first table entries:")
    for addr, target in ptrs[:12]:
        print(f"  0x{addr:08X} -> 0x{target:08X}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
