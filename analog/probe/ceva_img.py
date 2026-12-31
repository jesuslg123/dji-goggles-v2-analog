#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""ceva_img.py cp_X*.bin...: list the load blocks of a decrypted CEVA DSP image and print
statistics that hint at the instruction encoding. No disassembler: the XC4500 forms we know come
from the Goggles 3 notes (github.com/pierluigizagaria/sparrow2-dsp-notes, docs/instructions.md).

Byte order: the image stores each 16-byte program group reversed. Reversing the bytes inside every
16-byte group gives *logical* order, opcode most significant byte first, the order those notes use
(docs/ceva-offload.md section 5). All output below is in logical order, as big-endian 16-bit units.

Block format (docs/sesion-2026-12-08-hallazgos-y-arquitectura.md §2.1): 32-byte header
<mem_type u32, byte_size u32, dsp_addr u32, 5 x u32 zero>, then byte_size bytes; a zero header ends it.
mem_type 1 = program, 2 = data.

  --dump-code DIR   also write each program region, in logical order, to DIR/<name>_<addr>.bin
  --find HEX        print every program group (16 B) whose logical bytes contain HEX, with the
                    group before and after (repeatable)
  --dis ADDR:LEN    list LEN bytes from DSP address ADDR (hex) as 16-bit units, decoding the
                    forms in docs/ceva-offload.md section 5: calls, jumps, move-immediate,
                    nop/ret/push/pop retreg (repeatable)
"""
import collections
import os
import struct
import sys


def blocks(buf):
    off = 0
    while off + 32 <= len(buf):
        mt, size, addr = struct.unpack_from('<3I', buf, off)
        if mt == 0 and size == 0:
            return
        yield mt, addr, buf[off + 32:off + 32 + size]
        off += 32 + size


def regions(blks):
    """Merge consecutive blocks of the same type whose addresses are contiguous."""
    out = []
    for mt, addr, data in blks:
        if out and out[-1][0] == mt and out[-1][1] + len(out[-1][2]) == addr:
            out[-1][2] += data
        else:
            out.append([mt, addr, bytearray(data)])
    return out


def logical(code, addr):
    """Reverse the bytes inside each 16-byte group (program regions start 16-byte aligned)."""
    if addr % 16:
        raise ValueError('program region 0x%08X not 16-byte aligned' % addr)
    code = bytes(code) + bytes(-len(code) % 16)
    return b''.join(code[i:i + 16][::-1] for i in range(0, len(code), 16))


def units(b):
    return ' '.join(b[i:i + 2].hex() for i in range(0, len(b), 2))


def find(code, addr, pat):
    """Yield (group address, context) for each logical hit of pat; context is 3 groups."""
    i = code.find(pat)
    while i >= 0:
        g = i - i % 16
        ctx = '\n'.join('         %08X  %s' % (addr + o, units(code[o:o + 16]))
                        for o in (g - 16, g, g + 16) if 0 <= o < len(code))
        yield addr + g, ctx
        i = code.find(pat, i + 1)


NAMES = {0x3ca0: 'nop', 0x3c1f: 'ret', 0x5c90: 'push retreg', 0x5c10: 'pop retreg'}
CALL = (0x6db, 0x4db)   # w1 >> 5 for db6x / 9b6x
JUMP = (0x6d5, 0x4d5)   # daax / 9aax


def decode(u, i, pc):
    """Decode the instruction at unit index i (address pc). Return (text, units used)."""
    w = u[i:i + 4] + [None] * (4 - len(u[i:i + 4]))
    pre = w[0] is not None and w[0] >> 8 == 0xf8 and w[1] is not None
    imm, j = ((((w[0] & 0xff) << 16) | w[1]), 2) if pre else (0, 0)
    w1, w2 = w[j], w[j + 1]
    if w1 is not None and w2 is not None:
        # Branch: field14 = (w1 & 0x1f) << 9 | w2 >> 7, low 5 bits of w2 all ones; value in units.
        if w2 & 0x1f == 0x1f and w1 >> 5 in CALL + JUMP:
            v = (imm << 14) | ((w1 & 0x1f) << 9) | (w2 >> 7)
            if pre and v & (1 << 37):
                v -= 1 << 38
            if not pre and v & 0x2000:
                v -= 0x4000
            if w1 >> 5 in CALL:
                return 'call %08X' % (2 * v), j + 2
            return 'jmp  %08X' % (pc + 2 * v), j + 2
        # Move immediate (b3b4/b3b5/f3b4/f3b5): imm12 = bits 16..5, register = bits 4..0.
        if w1 & 0xbffe == 0xb3b4:
            word = (w1 << 16) | w2
            return 'movi 0x%X -> reg %d' % ((imm << 12) | ((word >> 5) & 0xfff), w2 & 0x1f), j + 2
    if w[0] in NAMES:
        return NAMES[w[0]], 1
    return '', 1


def dis(code, addr, start, length):
    u = [int.from_bytes(code[i:i + 2], 'big') for i in range(0, len(code), 2)]
    i = (start - addr) // 2
    while i < len(u) and addr + 2 * i < start + length:
        text, n = decode(u, i, addr + 2 * i)
        print('       %08X  %-20s %s' % (addr + 2 * i, ' '.join('%04x' % x for x in u[i:i + n]), text))
        i += n


def code_stats(code):
    w16 = collections.Counter(struct.unpack_from('>%dH' % (len(code) // 2), code))
    w32 = collections.Counter(struct.unpack_from('>%dI' % (len(code) // 4), code))
    zeros = code.count(0) / max(1, len(code))
    # Byte-position entropy proxy: distinct values per offset mod 4.
    lanes = [len(set(code[i::4])) for i in range(4)]
    return w16.most_common(6), w32.most_common(6), zeros, lanes


def main(argv):
    dump, pats, spans = None, [], []
    while len(argv) > 2 and argv[1] in ('--dump-code', '--find', '--dis'):
        if argv[1] == '--dump-code':
            dump = argv[2]
            os.makedirs(dump, exist_ok=True)
        elif argv[1] == '--find':
            pats.append(bytes.fromhex(argv[2]))
        else:
            a, n = argv[2].split(':')
            spans.append((int(a, 16), int(n, 16)))
        argv = argv[:1] + argv[3:]
    for path in argv[1:]:
        buf = open(path, 'rb').read()
        name = os.path.basename(path).rsplit('.', 1)[0]
        print('%s (%d B)' % (path, len(buf)))
        for mt, addr, data in regions(blocks(buf)):
            kind = {1: 'code', 2: 'data'}.get(mt, 'type%d' % mt)
            print('  %-4s 0x%08X..0x%08X  %7d B' % (kind, addr, addr + len(data), len(data)))
            if mt != 1:
                continue
            data = logical(data, addr)
            for pat in pats:
                for g, ctx in find(data, addr, pat):
                    print('       %s in group %08X\n%s' % (pat.hex(), g, ctx))
            for a, n in spans:
                if addr <= a < addr + len(data):
                    dis(data, addr, a, n)
            if len(data) >= 64:
                w16, w32, zeros, lanes = code_stats(data)
                print('       top u16 %s' % ' '.join('%04X:%d' % kv for kv in w16))
                print('       top u32 %s' % ' '.join('%08X:%d' % kv for kv in w32))
                print('       zero bytes %.1f %%, distinct bytes per lane (mod 4) %s' % (zeros * 100, lanes))
                if dump:
                    open(os.path.join(dump, '%s_%08X.bin' % (name, addr)), 'wb').write(data)


if __name__ == '__main__':
    main(sys.argv)
