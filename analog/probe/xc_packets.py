# SPDX-License-Identifier: GPL-2.0-only
"""XC4500 native packet helpers: spacing, transfers and boundaries."""
import struct


# Six NOP packets after each vector instruction cover the longest measured
# dependency window on silicon. See docs/xc4500-hook-surface.md.
NOP = bytes.fromhex("3ca0")
PAD = NOP * 6
PHASE_SETUP_STRIDE = 1632


def pad(raw):
    return raw + PAD


def load_raw(base, reg, stride):
    word = (0xc7404000 | ((reg & 3) << 15) | ((reg >> 2) << 19)
            | (base << 3) | (((stride >> 5) & 1) << 18))
    ext = 0x3800 | ((stride >> 6) & 1023)
    return struct.pack(">IH", word, ext)


def phase_setup(stride=PHASE_SETUP_STRIDE):
    raw = pad(load_raw(1, 12, stride)) + pad(load_raw(1, 12, -stride))
    return raw, f"phase setup vo0 offset 0x{stride:X}"


def transfer(raw):
    """Return (is store, pointer register, bytes per unit, post-increment)."""
    word, ext = struct.unpack(">IH", raw[:6])
    base = (word >> 3) & 7
    if word & 0x00800000:
        width = {1: 8, 2: 16, 4: 32}[(word >> 12) & 7]
        # The low two bits of ext also select the source register: keep them 0.
        imm = ((ext & 1023) << 6) | ((word >> 13) & 48) | ((word >> 6) & 8)
        return True, base, width, (imm ^ 32768) - 32768
    imm = ((ext & 1023) << 6) | ((word >> 13) & 32)
    return False, base, 32, (imm ^ 32768) - 32768


def instr_size(data, pos=0):
    """Length in bytes of the packet starting at data[pos]."""
    first = data[pos:pos+2]
    if first in (NOP, bytes.fromhex("3c1f")):
        return 2
    if data[pos] in (0xc7, 0xd8):
        return 6
    if first in (b"\xaf\x77", b"\xbf\xd9", b"\xbf\xda", b"\xbf\xf4"):
        return 4
    op = int.from_bytes(first, "big")
    if op in (0xbfe4, 0xbfe5, 0xbfe6):
        return 4
    if op in (0xffe4, 0xffe5, 0xffe6):
        return 6
    if data[pos] in (0xd6, 0xee):
        return 6
    raise ValueError(f"unknown packet opcode 0x{op:04x} at {pos}")


def packets(data):
    """Yield (offset, packet bytes) for every instruction and NOP packet."""
    pos = 0
    while pos < len(data):
        size = instr_size(data, pos)
        yield pos, data[pos:pos+size]
        pos += size


def flow(image):
    """Instructions in the order the core issues them, NOPs included.

    SQ.bkrep branches back two packets after its endpoint, so those two packets
    run on every pass.
    """
    chunks = dict(packets(image))
    pc = trips = 0
    start = end = slots = None
    while True:
        raw = chunks[pc]
        yield raw
        if raw == b"\x3c\x1f":
            return
        if raw[0] == 0xd8:
            word = int.from_bytes(raw[:4], "big")
            trips, start = word & 127, pc + len(raw)
            end = pc + 2*((word >> 7) & 0x1fff)
        if slots is not None:
            slots -= 1
        elif pc == end and trips:
            slots = 2
        pc += len(raw)
        if slots == 0:
            trips, slots, pc = trips - 1, None, start
