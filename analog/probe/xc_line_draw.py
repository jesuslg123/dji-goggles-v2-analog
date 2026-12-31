# SPDX-License-Identifier: GPL-2.0-only
"""One picture line for the XC4500: the drawing code for core #1.

Gives the same bytes as cvbs_job_draw() in src/cvbs_line_draw.c, for lines
with colour at 7.68 Msps, NTSC or PAL: both show 52.66 us. Offline only: nothing here has run on the
goggles. See xc_line_code.py for the instructions it uses.

Six routines, called one after the other, because each has eight pointers:

  split    8-bit samples -> 16 bit, and luma and chroma apart
  luma     peaking, black level, gain, 720 pixels
  mix      the subcarrier's phase, and chroma times its sine and cosine
  box      8x4 box as five means of two
  tint     notch, gain, bytes around 128
  color    360 pixels, mean with the line before, limits, Cb and Cr together

Unit 0 draws the left part (368 luma pixels, 184 of colour) and unit 1 the
rest. A row is 64 bytes: 32 for each unit. Rows between blocks overlap by half:
row j is the chunks j and j+1 of eight samples. So any window of nine samples
is inside one row, whatever its start.
"""
import argparse
from functools import lru_cache
from multiprocessing import Pool
from pathlib import Path
import struct

from xc_line_code import Code, Part, Ready, Table, build, eights, finish, halfwords, lanes, same, schedule, selector
from xc_native_image import hw_image

SPLIT = 368                 # first luma pixel of unit 1, a multiple of 16
STEP, COUNT = 36812, 406    # samples per pixel, Q16, and per line: 52.66 us at 7.68 Msps
IMAGE = 7                   # distance of the notch in `tint`
ORIGIN = SPLIT*STEP >> 16   # sample of the line where unit 1 counts from
BEFORE = 24                 # samples that each unit gets in front of its first one

# Buffer, in bytes. The constant table goes after it.
NAMES = ("blank", "gain", "notch_side", "image_side", "scale_cb", "scale_cr", "sub", "comb",
         "sin8", "cos8")
PARAM = {n: 64*k for k, n in enumerate(NAMES)}     # the same number in all words of a row,
FACTORS = ("gain", "notch_side", "image_side", "scale_cb", "scale_cr", "sin8", "cos8")   # or in all halfwords
PHASOR = 64*len(NAMES)      # eight sines, eight cosines: at the start, and at RESEED
INPUT, INPUT_ROWS = PHASOR + 64, 8                  # 32 samples per unit and row
STATE = INPUT + 64*INPUT_ROWS                       # colour of the line before
LUMA = STATE + 64*12
COLOR = LUMA + 64*12
SLOT = [COLOR + 64*12 + 64 + 64*36*k for k in range(5)]    # scratch, used again and again
SIZE = SLOT[4] + 64*35
WIDE, FLAT, CHROMA = SLOT[:3]
LEVEL = SLOT[0]
PHASES, MIXED = SLOT[1], SLOT[3:5]
BOX, SMOOTH, TINT = SLOT[0:2], SLOT[3:5], SLOT[0]

ONES = same(-1)
UPPER = [8, 9, 10, 11, 12, 13, 14, 15] + [0]*8
# Search results: --search looks for better first numbers. The others are small changes, each kept because
# it made the block shorter: see schedule().
SEEDS = {
    "unpack": 157,
    "notch": (11, 73132, 82023, 76603, 37370, 34731, 87959, 40918, 89500, 79017),
    "level": (175, 449, 19313, 72981, 92210, 72322, 30353, 73304, 35277, 71015, 96419, 87904, 58364, 6494,
        44423, 10019, 89550),
    "scale": (357, 54740, 17321, 21896, 29458, 61312, 14168, 96955, 34132, 11628, 49879, 52499, 31363,
        73165, 72660),
    "seed0": 0,
    "mix0": (0, 8132, 71114, 45904),
    "seed2": 0,
    "mix2": (0, 8132, 71114, 45904),
    "seed26": 0,
    "mix26": (0, 8132, 71114, 45904),
    "box": (122, 76259, 39408, 9349, 47276, 3431, 75520, 72358, 85692, 38588),
    "last_mean": (152, 8283, 3649),
    "tint_first": (175, 17830, 53335, 38590, 16582, 50042, 78967, 43828, 68829, 55399, 72105, 90649, 68763,
        60730, 93375, 60167, 67603, 91044, 73569, 20240, 59820, 78869, 15860, 94624, 52849, 41582),
    "tint": (167, 4217, 36716, 16556, 78482, 18439, 62024, 76942, 3130, 33522, 39832, 36362, 24293, 53136,
        4972),
    "tint_last": (160, 96941, 83273, 23643, 86386, 5316, 20354, 84286, 27090, 44820, 98841, 19582),
    "color": (66, 16401, 62882, 52360, 1971, 86392, 15985, 68770, 52171, 46651, 44834, 62691, 99204, 49940,
        4009, 97231, 48323, 30234, 90769, 14242, 64788, 91908, 80735, 95881, 16078, 72038, 19694, 42144,
        70522, 91361, 36606, 33093, 85226, 7426, 43458),
}


def around(part, left, right):
    return part.shift(part.add(left, right), -1)


def unpack(part):
    row = part.load(0, INPUT)
    even = part.shift(part.band(row, same(0x00ff00ff)), 8)
    odd = part.band(row, same(0xff00ff00))
    for c in range(4):
        halves = [4*c + j//2 for j in range(8)] + [0]*8
        x = part.xor(part.band(part.perm(even, halves), same(0x0000ffff)),
                     part.band(part.perm(odd, halves), same(0xffff0000)))
        part.put_half_rows(2, WIDE + 64*c, x)


def notch(part, chunks):
    """Chunk c: samples 8c-21 .. 8c-14, for both luma and chroma."""
    side = part.factor(5, PARAM["notch_side"])
    for c in range(chunks):
        row = part.load(3, WIDE + 64*c)     # samples 8c-24 .. 8c-9
        left, x, right = (part.sample(row, 2+k) for k in range(3))
        chroma = part.mulr(part.sat16(part.sub(x, around(part, left, right))), side)
        # No limit is needed here: notch_side is 0..32767, so the result is between x and its neighbours' mean.
        part.put_half_rows(4, FLAT + 64*c, part.pack(part.sub(x, chroma)))
        part.put_half_rows(6, CHROMA + 64*c, part.pack(chroma))


def level(part, chunks, first=0):
    """Chunk c: samples 8c .. 8c+7."""
    blank, gain = part.load(5, PARAM["blank"]), part.factor(5, PARAM["gain"])
    for c in range(first, first + chunks):
        row = part.load(3, FLAT + 64*(c + 2))       # samples 8c-5 .. 8c+10
        left, x, right = (part.sample(row, 4+k) for k in range(3))
        detail = part.sat16(part.sub(x, around(part, left, right)))
        detail = part.shift(part.add(part.add(detail, detail), detail), -4)     # 6144/32768 = 3/16
        y = part.sat16(part.add(x, detail))
        y = part.shift(part.sub(y, blank), -1)
        y = part.shift(part.mul(y, gain), -15)
        part.put_half_rows(6, LEVEL + 64*c, part.pack(part.ceiling(part.floor(y), 255)))


# Position of each unit's first pixel after its own origin, Q16.
START = (0, SPLIT*STEP - (ORIGIN << 16))
# 128 luma pixels take 71.9 samples, almost nine rows of eight. So the code repeats every 128 pixels
# and only its constants change: straight code for the whole line would not fit the program cache.
TURNS = 3
TURN_PIXELS, TURN_ROWS = 128, 9


def join(rows):
    """One constant per turn, one after another."""
    return tuple(v for row in rows for v in row)


def places(first, offsets):
    """For eight pixels per unit, in each turn: the sample left of each if `sub` were 0, counted from
    the turn's first row; the start, to add to `sub`; and the fractions to add to that >> 8."""
    base, starts, rest = [], [], []
    for t in range(TURNS):
        for u in (0, 1):
            at = START[u] + (first + t*TURN_PIXELS)*STEP
            starts.append((at,)*8)
            for more in offsets:
                b = ((at >> 8) + more) >> 8
                base.append(b - 8*TURN_ROWS*t)
                rest.append((more - b*256) & 0xffffffff)
    return base, join(starts), tuple(rest)


def neighbours(part, row, at):
    """The three neighbours of eight pixels, each packed. at: halfword numbers in the row."""
    return [Ready(part.emit("permute", "permute", (row,), selector=join(
        selector([[b + n for b in at[k:k+8]] + [0]*8 for k in (m, m+8)]) for m in range(0, len(at), 16))))
        for n in range(3)]


def weights(part, groups):
    """Factors of the three neighbours for two groups of eight pixels; they add up to 256. The place f between
    the first and the last is 0..511: `sub` adds less than one sample, so three neighbours are enough."""
    starts, rests = zip(*groups)
    start, rest = (), ()
    for k in range(len(starts[0])//8):
        start += (starts[0][8*k],)*4 + (starts[1][8*k],)*4
        w = [v & 0xffff for rows in rests for v in rows[8*k:8*k + 8]]
        rest += tuple(a | b << 16 for a, b in zip(w[0::2], w[1::2]))
    f = part.perm(part.shift(part.add(part.load(5, PARAM["sub"]), start), -8), [0]*8 + [8]*8)
    f = part.add16(f, rest)
    past = part.band(f, halfwords(256))
    over = part.band(f, part.sub(past, part.shift(past, -8)))       # max(f - 256, 0)
    low = part.sub(f, over)                                         # min(f, 256)
    both = part.sub(halfwords(256), low), part.sub(low, over), over
    yield [Ready(x) for x in both]
    yield [Ready(part.perm(x, UPPER)) for x in both]        # only now: registers are scarce


def blend(part, near, factors):
    """The mixed value times 256, with the rounding added."""
    total = same(128)
    for x, w in zip(near, factors):
        total = part.add(part.mul(x, w), total)
    return total


def scale(part):
    for g in range(0, TURN_PIXELS//8, 2):
        base, *groups = zip(*(places(g*8, [((h + k)*STEP + 128) >> 8 for k in range(8)]) for h in (0, 8)))
        both = []
        for at, factors in zip(base, weights(part, list(zip(*groups)))):
            row = min(at)//8
            both.append(blend(part, neighbours(part, part.load(3, LEVEL + 64*row), [b - 8*row for b in at]), factors))
        # Halfword 2k gets pixel k and halfword 2k+1 pixel k+8.
        x = part.add(part.shift(both[0], -8), part.shift(part.band(both[1], same(0xff00)), 8))
        even = part.perm(x, [0, 4, 8, 12, 1, 5, 9, 13] + [0]*8)
        odd = part.perm(x, [2, 6, 10, 14, 3, 7, 11, 15] + [0]*8)
        part.store(7, LUMA + 64*(g//4) + 8*(g % 4), part.add(even, part.shift(odd, 8)), 16)


# Mixed samples are counted as in the C code: 0 is five samples before the line's first.
# Chunk k is 8(k-2) .. in unit 0 and RESEED + 8k .. in unit 1. Unit 0's first two are zero.
RESEED = 192
LATE = lanes(lambda u, k: u)
AGAIN = RESEED//8 + 2       # chunk where unit 0 comes to RESEED, as unit 1 does at its first


def seed(part, k):
    """The phasors of chunk k, where unit 0 starts again. Unit 1 starts at chunk 0."""
    if k == 0:
        row = part.band(part.load(5, PHASOR), LATE)
    else:
        first = part.load(5, PHASOR)
        if k == AGAIN:
            first = part.perm(part.load(5, PHASOR + 32), range(16))
        row = part.choose(first, part.load(3, PHASES + 64*k), LATE)
    part.store(2, PHASES + 64*k, row, 32)


def mix(part, k):
    """Chroma of chunk k times its phasors, and those of the next chunk, eight samples further on."""
    row = part.load(3, PHASES + 64*k)
    s, c = Ready(row), Ready(part.perm(row, UPPER))
    x = Ready(part.eight(part.load(3, CHROMA + 64*k), 0, 2))
    for base, to, phasor in ((6, MIXED[0], s), (7, MIXED[1], c)):
        part.put_half_rows(base, to + 64*k, part.pack(part.mulr(x, phasor)))
    sr, cr = (part.factor(5, PARAM[n]) for n in ("sin8", "cos8"))
    sine = part.add(part.mulr(s, cr), part.mulr(c, sr))
    cosine = part.sub(part.mulr(c, cr), part.mulr(s, sr))
    for n, x in enumerate((sine, cosine)):
        part.store(2, PHASES + 64*(k+1) + 16*n, part.pack(part.sat16(x)), 16)


def lag(part, x, n):
    return part.perm(x, [max(h - n, 0) for h in range(16)])


def mean16(part, a, b):
    """(a + b) >> 1 in 16 bits, also when the sum does not fit."""
    return part.add16(part.band(a, b), part.half16(part.xor(a, b)))


def box(part, chunks):
    """Four of the five means. The later sums fit 16 bits: see test_sums_fit."""
    for k in range(chunks):
        for base, rows, to in ((2, MIXED[0], BOX[0]), (4, MIXED[1], BOX[1])):
            x = part.load(3, rows + 64*(k-1))       # chunks k-1 and k
            x = mean16(part, x, lag(part, x, 1))
            x = part.xor(x, ONES)                   # rounding up is rounding down of -x-1
            x = part.xor(mean16(part, x, lag(part, x, 1)), ONES)
            x = part.half16(part.add16(x, lag(part, x, 2)))
            x = part.half16(part.add16(part.add16(x, lag(part, x, 2)), halfwords(1)))
            part.put_half_rows(base, to + 64*k, part.perm(x, UPPER))


def last_mean(part, chunks):
    for k in range(chunks):
        for base, rows, to in ((6, BOX[0], SMOOTH[0]), (7, BOX[1], SMOOTH[1])):
            x = part.load(3, rows + 64*(k-1))
            x = part.half16(part.add16(x, lag(part, x, 4)))
            part.put_half_rows(base, to + 64*k, part.perm(x, UPPER))


def tint(part, first, chunks):
    """Chunk c: samples 8c-7 .. 8c of each unit, Cb in the low byte and Cr in the high one. Row k
    of SMOOTH starts at 8k-26 in unit 0 and at 8k-24 in unit 1."""
    side, *gains = (part.factor(5, PARAM[n]) for n in ("image_side", "scale_cb", "scale_cr"))
    for c in range(first, first + chunks):
        at = lambda u, k: u*ORIGIN + 8*c - 7 + k
        start = eights(lambda u, k: 0 <= at(u, k) < IMAGE)
        end = eights(lambda u, k: at(u, k) + IMAGE > COUNT)
        both = []
        for rows, gain in zip(SMOOTH, gains):
            left, x, right = (part.eight(part.load(3, rows + 64*(c+k)), 5-k, 3-k) for k in (1, 2, 3))
            # Outside the line, the notch takes the sample of the other side.
            if any(start):
                left = part.choose(left, right, start)
            if any(end):
                right = part.choose(right, left, end)
            # 16 bits are enough: see test_sums_fit. And x - y is ~(~x + y).
            other = part.xor(x, ONES)
            away = part.xor(part.add16(part.half16(part.add16(left, right)), other), ONES)
            x = Ready(part.xor(part.add16(part.pack(part.mulr(Ready(away), side)), other), ONES))
            x = part.shift(part.add(part.mul(x, gain), same((128 << 15) + 16384)), -15)
            both.append(part.ceiling(part.floor(x), 255))
        part.put_half_rows(6, TINT + 64*c, part.pack(part.add(both[0], part.shift(both[1], 8))))


LOW, HIGH = same(0x00ff00ff), same(0xff00)


def limits(part, x):
    """All bytes to 16..240, by the upper half of each: clear the lower half if the upper is 15 or 0,
    and then add 16 if it was 0."""
    upper = part.band(x, same(0x70707070))
    most = part.band(part.add(upper, same(0x10101010)), x)                  # bit 7: it is 15
    none = part.sub(same(0x80808080), upper)
    none = part.band(none, part.xor(none, x))                               # bit 7: it is 0
    most, none = (part.band(part.shift(y, -3), same(0x10101010)) for y in (most, none))
    either = part.add(most, none)
    lower = part.band(x, part.sub(either, part.shift(either, -4)))
    return part.add(part.xor(x, lower), none)


def window(part, rows, zero, base):
    """A row with all neighbours of eight pixels, and where they are in it. zero: sample of the first halfword."""
    row = min(base) - zero >> 3
    at = [b - zero - 8*row for b in base]
    x = part.load(3, rows + 64*row)
    if max(at) + 2 > 15:        # join two rows, the first one moved down
        n = min(at)
        rest = [h if h < 16 - n else None for h in range(16)]
        x = part.choose(part.perm(x, [15 if h is None else h + n for h in rest]),
                        part.perm(part.load(3, rows + 64*(row + 2)), [h - 16 + n if h >= 16 - n else 0 for h in range(16)]),
                        tuple(sum(0xffff << 16*b for b in (0, 1) if rest[2*k + b] is None) for k in range(8))*2)
        at = [a - n for a in at]
    return x, at


def both_colours(part, near, factors):
    """Eight pairs of Cb and Cr from their neighbours."""
    cb = blend(part, [Ready(part.band(x, LOW)) for x in near], factors)
    cr = blend(part, [Ready(part.band(part.shift(x, -8), LOW)) for x in near], factors)
    return part.add(part.shift(cb, -8), part.band(cr, HIGH))


def finish_colour(part, pairs, state, to):
    new = part.perm(part.add(pairs[0], part.shift(pairs[1], 16)),
                    [*range(0, 16, 2), *range(1, 16, 2)])
    # Mean with the line before, rounded down; without `comb`, the new one alone.
    other = part.band(part.xor(new, part.load(6, state)), part.load(5, PARAM["comb"]))
    mean = part.add(part.xor(new, part.band(new, other)),
                    part.band(part.shift(other, -1), same(0x7f7f7f7f)))
    part.store_row(4, state, part.band(new, new))
    part.store_row(2, to, limits(part, mean))


def color(part):
    for g in range(0, TURN_PIXELS//16, 2):
        base, *groups = zip(*(places((g + h)*16, [(2*k*STEP + 128) >> 8 for k in range(8)]) for h in (0, 1)))
        pairs = []
        for at, factors in zip(base, weights(part, list(zip(*groups)))):
            near = [x.value for x in neighbours(part, *window(part, TINT, -7, at))]
            pairs.append(both_colours(part, near, factors))
        finish_colour(part, pairs, STATE + 32*g, COLOR + 32*g)


def _parts():
    def part(name, write, *args, passes=1, step=None, varies=False):
        code = Code()
        write(code, *args)
        finish(code)
        return Part(name, code, SEEDS.get(name), passes, step or {}, varies)

    yield "split", [part("unpack", unpack, passes=8, step={0: 64, 2: 256}),
                    part("notch", notch, 4, passes=8, step={3: 256, 4: 256, 6: 256})]
    yield "luma", [part("level", level, 4, passes=7, step={3: 256, 6: 256}), 
                   part("scale", scale, passes=TURNS, step={3: 64*TURN_ROWS, 7: 256}, varies=True)]
    move = {b: 64 for b in (2, 3, 6, 7)}
    yield "mix", [p for k, end in ((0, 2), (2, AGAIN), (AGAIN, 32)) for p in (
        part(f"seed{k}", seed, k), part(f"mix{k}", mix, k, passes=end - k, step=move))]
    yield "box", [part("box", box, 4, passes=8, step={2: 256, 4: 256, 3: 256}),
                  part("last_mean", last_mean, 4, passes=8, step={6: 256, 7: 256, 3: 256})]
    yield "tint", [part("tint_first", tint, 0, 3),
                   part("tint", tint, 3, 2, passes=11, step={3: 128, 6: 128}),
                   part("tint_last", tint, 25, 2)]
    yield "color", [part("color", color, passes=TURNS, step={3: 64*TURN_ROWS, 2: 256, 4: 256, 6: 256}, varies=True)]


@lru_cache(None)
def routines():
    return dict(_parts())


def assemble():
    """Return ({name: (code, first offset of r0 to r7)}, table)."""
    table = Table()
    return {n: build(parts, table) for n, parts in routines().items()}, table.bytes()


def buffer(numbers, phasors, samples, state=bytes(64*12)):
    """The filled buffer. numbers: NAMES. phasors: eight sines and eight cosines, Q15,
    at mixed sample 0, and the same at RESEED.
    samples: signed bytes, from BEFORE in front of the line's first one."""
    out = bytearray(SIZE)
    for name, at in PARAM.items():
        struct.pack_into("<16I", out, at, *(halfwords if name in FACTORS else same)(numbers[name]))
    out[PHASOR:PHASOR+64] = struct.pack("<32h", *phasors[0], *phasors[1])
    for u, origin in enumerate((0, ORIGIN)):
        for r in range(INPUT_ROWS):
            piece = samples[origin + 32*r:origin + 32*r + 32]
            out[INPUT + 64*r + 32*u:INPUT + 64*r + 32*u + 32] = piece.ljust(32, b"\0")
    out[STATE:STATE+64*12] = state
    return out


def pixels(memory, at):
    """720 finished bytes: LUMA, or COLOR as pairs of Cb and Cr."""
    rows = [bytes(memory[at + 32*k:at + 32*k + 32]) for k in range(24)]
    return (b"".join(rows[0::2])[:SPLIT] + b"".join(rows[1::2]))[:720]


def _try(job):
    name, seed = job
    part = next(p for parts in routines().values() for p in parts if p.name == name)
    plan = schedule(part.code, seed)
    return (plan[-1][0] + 1 if plan else 1 << 30), seed, name


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, nargs="?")
    parser.add_argument("--search", type=int, metavar="TRIES", help="look for better seeds")
    parser.add_argument("--first", type=int, default=0, help="first seed to try")
    parser.add_argument("--only", help="search this block only")
    args = parser.parse_args()
    if args.search:
        parts = [p for parts in routines().values() for p in parts if args.only in (None, p.name)]
        with Pool(4) as pool:
            found = pool.map(_try, [(p.name, s) for p in parts
                                    for s in range(args.first, args.first + args.search)], chunksize=2)
        for p in parts:
            length, seed = min(x[:2] for x in found if x[2] == p.name)
            print(p.name, len(p.code.items), "operations,", length, "packets,", p.passes, "passes, seed", seed)
        raise SystemExit
    code, constants = assemble()
    for name, (image, first) in code.items():
        print(f"{name}: {len(image)} code bytes, pointers {first}")
    print(f"{len(constants)} table bytes, {SIZE} buffer bytes")
    if args.directory:
        args.directory.mkdir(parents=True, exist_ok=True)
        for name, (image, _) in code.items():
            (args.directory / f"{name}_hw.bin").write_bytes(hw_image(image))
        (args.directory / "table.le32").write_bytes(constants)
