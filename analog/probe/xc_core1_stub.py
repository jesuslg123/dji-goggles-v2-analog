# SPDX-License-Identifier: GPL-2.0-only
"""Build small code for the second XC4500.

It stands in for the handler of event 0x21, which that core gets when Linux tunes the radio.
It adds one to a word in shared DDR and jumps to the stock handler, with the registers, the
stack and the return address as they were. With --paint it first fills a band of the frame that
the viewer's "panel" source shows: a fixed number of stores, no wait. Only writes a file.
"""
import argparse
from pathlib import Path

from xc_bench_stub import cells, check_code, count, image, jump, mov
from xc_dma_stub import branch_if

EVENT = 0x21
ENTRY = 0x11FB190C + 4*EVENT    # 0x11FB1990, a word in DDR
STOCK = 0x62A8                  # what that word holds in V01.07
COUNTER = 0x0BBDF180            # not used by the core #0 stubs

FRAME, STRIDE, ROWS = 0x0B9E0000, 768, 576      # PANEL_PHYS and the picture in analog_view.c
BAND = (256, 320)               # rows
LEVEL = 0x7E7E7E7E              # brighter than the background, 40
STORE_NEXT = "5E5A"             # LS0.st{dw} r2,(r3)+
NOT_AT_END = "B3A85083"         # SC.cmps{neq} r3,r4,prg0


def hook(address, paint=False):
    check_code(address)
    return image((band(address) if paint else []) + count(COUNTER) + [jump(STOCK)])


def band(address):
    """Fill the band, eight words per pass. prg0 changes: the stock handler sets its own."""
    first, last = (FRAME + STRIDE*row for row in BAND)
    assert FRAME <= first < last <= FRAME + STRIDE*ROWS and (last - first) % 32 == 0
    out = cells("5C82 5C83 5C84") + [mov(first, 3), mov(LEVEL, 2), mov(last, 4)]
    again = address + 16*len(out)
    return (out + cells(STORE_NEXT)*8 + cells(NOT_AT_END) + [branch_if(again)]
            + cells("5C04 5C03 5C02"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--address", type=lambda s: int(s, 0), required=True)
    parser.add_argument("--paint", action="store_true")
    args = parser.parse_args()
    args.output.write_bytes(hook(args.address, args.paint))
