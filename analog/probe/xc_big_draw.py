# SPDX-License-Identifier: GPL-2.0-only
"""One picture line for the XC4500, in the six sizes of the bigger picture: 540x360 to 1080x720.

What does not depend on the size comes from xc_line_draw.py: `split`, `mix`, `box`, `tint` and the levels of
`luma`. New here are the steps from samples to pixels, drawn at the final width at once, and the rows between two
lines of a field. Gives the same bytes as src/cvbs_line_big.c. Offline only: nothing here has run on the goggles.

A line shows 405 samples in WIDTH pixels. Each size has a TURN of pixels that takes a whole number of rows of eight
samples, so the same code and constants do the whole line. Unit 0 draws the first `split` pixels and unit 1 the rest.
"""
from functools import lru_cache

import xc_line_draw as draw
from xc_line_code import Code, Part, Table, build, finish, lanes, same
from xc_line_draw import ORIGIN, blend, neighbours, weights, window

SAMPLES = 405
#         width, split, turn: include/cvbs_big.h has the first two too
SIZES = ((540, 272, 64), (648, 328, 64), (756, 384, 224), (864, 440, 256), (972, 496, 96), (1080, 544, 64))
ROWS = 18                                   # 32 pixels per unit in each: the longest unit has 544
LUMA, COLOR = draw.STATE, draw.STATE + 64*ROWS      # in the place of the rows of the picture dot for dot
STATE = draw.SIZE                           # colour of the line before
SIZE = STATE + 64*ROWS

# Finished rows in order. WIDE pixels go to the frame, with black at both sides.
WIDE = 1152
ROOM = WIDE + 64                            # the last stores also write past them
LINE, LINE_UV, BEFORE, BEFORE_UV, OUT, OUT_2 = (SIZE + ROOM*k for k in range(6))
END = SIZE + 6*ROOM
BLACK = {LUMA: 0, COLOR: 0x80808080}


def margin(width):
    """Black pixels at the left: a multiple of 16, as the stores need."""
    return (WIDE - width)//2 & ~15


def place(width, x):
    """Sample of a pixel, Q16."""
    return x*SAMPLES*65536//width


def places(size, first, count, apart):
    """As in xc_line_draw.py, for the pixels first, first + apart... of each unit."""
    width, split, _ = size
    base, starts, rest = [], [], []
    for u in (0, 1):
        at = place(width, first + u*split)
        for k in range(count):
            more = place(width, first + u*split + k*apart) - at + 128 >> 8
            left = (at - (u*ORIGIN << 16) >> 8) + more >> 8
            base.append(left)
            rest.append(more - left*256 & 0xffffffff)
        starts += [at - (u*ORIGIN << 16) & 0xffffffff]*8
    return base, tuple(starts), tuple(rest)


def scale(part, size):
    for g in range(0, size[2], 16):
        base, *groups = zip(*(places(size, g + h, 8, 1) for h in (0, 8)))
        both = []
        for at, factors in zip(base, weights(part, list(zip(*groups)))):
            both.append(blend(part, neighbours(part, *window(part, draw.LEVEL, 0, at)), factors))
        x = part.add(part.shift(both[0], -8), part.shift(part.band(both[1], same(0xff00)), 8))
        even = part.perm(x, [0, 4, 8, 12, 1, 5, 9, 13] + [0]*8)
        odd = part.perm(x, [2, 6, 10, 14, 3, 7, 11, 15] + [0]*8)
        part.store(7, LUMA + 64*(g//32) + g % 32, part.add(even, part.shift(odd, 8)), 16)


def color(part, size):
    for g in range(0, size[2], 32):
        base, *groups = zip(*(places(size, g + h, 8, 2) for h in (0, 16)))
        pairs = []
        for at, factors in zip(base, weights(part, list(zip(*groups)))):
            near = [x.value for x in neighbours(part, *window(part, draw.TINT, -7, at))]
            pairs.append(draw.both_colours(part, near, factors))
        draw.finish_colour(part, pairs, STATE + 2*g, COLOR + 2*g)


# The pixels in order, with black after them. A store writes the other unit's half 32 bytes further on, and the
# next stores cover that. Unit 1's pixels are loaded 32 bytes on, where unit 0 gets them.
def left_half(part, size, source, target, rows):
    to = target + margin(size[0])
    for r in range(rows):
        row = part.load(2, source + 64*r)
        if to % 32 == 0:
            part.store(4, to + 32*r, row, 32)
        else:
            part.store(4, to + 32*r, row, 16)
            part.store(4, to + 32*r + 16, part.perm(row, draw.UPPER), 16)


def right_half(part, size, source, target, first, rows):
    """32 pixels per row. In the last one, only some are of the line."""
    width, split, _ = size
    to = target + margin(width) + split
    for r in range(first, first + rows):
        row = part.load(3, source + 64*r + 32)
        left = width - split - 32*r
        if left <= 32:
            row = part.choose(row, same(BLACK[source]), lanes(lambda u, k: u or 4*k >= left))
        part.store(5, to + 32*r, row, 16)
        part.store(5, to + 32*r + 16, part.perm(row, draw.UPPER), 16)


def ordered(part, size, source, target):
    width, split, _ = size
    left_half(part, size, source, target, split + 31 >> 5)
    right_half(part, size, source, target, 0, width - split + 31 >> 5)


def mean(part, a, b):
    return part.add(part.band(a, b), part.band(part.shift(part.xor(a, b), -1), same(0x7f7f7f7f)))


def between(part, rows):
    """A row between two lines. Which lines the three pointers show decides how much of each: see MIXES."""
    for r in range(rows):
        x = mean(part, part.load(2, LINE + 64*r), part.load(3, LINE + 64*r))
        part.store_row(4, OUT + 64*r, mean(part, x, part.load(6, LINE + 64*r)))


# So many quarters of LINE, and the rest of BEFORE.
MIXES = ((BEFORE,)*3, (BEFORE, LINE, BEFORE), (BEFORE, BEFORE, LINE), (BEFORE, LINE, LINE), (LINE,)*3)


def keep(part, rows):
    """This line is the next one's line before."""
    for r in range(rows):
        for to, base, source, other in ((BEFORE, 4, LINE, 3), (BEFORE_UV, 5, LINE_UV, 2)):
            row = part.load(other, source + 64*r)
            part.store_row(base, to + 64*r, part.band(row, row))


# Search results: the instruction order of each routine, by name and width (0: the same for all).
SEEDS = {
    ('between', 0): 59,
    ('color', 540): (48952, 45026, 33823, 63266, 6874, 42728, 91962, 61928, 6644, 67818, 2596, 23953, 4395, 19842,
        50459, 39548, 69778, 74044, 65336, 94629),
    ('color', 648): (56189, 31697, 88876, 99710, 22553, 39720, 98306, 53556, 30650, 32952, 87211, 2042, 13734),
    ('color', 756): (42522, 36787, 3569, 20063, 5769, 67632, 12208),
    ('color', 864): (65295, 65278, 40439, 60245, 21927, 99158, 67768, 21256, 18055, 44842, 76745, 99966, 92093,
        18908, 56644, 33649, 33538, 91307, 80167, 16113, 45880, 48043, 59977, 74077),
    ('color', 972): (7254, 59807, 2248, 38017, 94382),
    ('color', 1080): (67673, 12932, 36593, 81349, 74447, 91190, 46410, 1099, 80762, 98504, 35327, 71352, 18559),
    ('colour rows', 540): (61914, 6984, 79291, 96260, 8291, 5085, 44486, 92871, 26534, 25419, 81572, 78943),
    ('colour rows', 648): (21008, 65470),
    ('colour rows', 756): (8679, 40902),
    ('colour rows', 972): (39022, 50699),
    ('colour rows', 1080): (65003, 22620, 43179, 95113),
    ('colour rows end', 864): (19995, 24831, 54770, 45303),
    ('colour rows left', 864): (12683, 74768),
    ('colour rows right', 864): (61383, 77122),
    ('keep', 0): (27343, 17657),
    ('level', 0): (23414, 14013, 57454, 57110, 61634, 43193, 45930),
    ('luma rows', 540): (84174, 17565, 76406, 65064),
    ('luma rows', 648): 4430,
    ('luma rows', 756): (2883, 34736, 11063),
    ('luma rows', 972): 10320,
    ('luma rows', 1080): (69418, 96432, 88857, 26466),
    ('luma rows end', 864): 78,
    ('luma rows left', 864): 79,
    ('luma rows right', 864): 79,
    ('scale', 540): (59482, 69965, 85405, 45807, 46505, 73282, 37157, 88519, 94111, 21324, 81311, 25491, 11019),
    ('scale', 648): (25071, 21781, 37749, 90755, 61418, 2407, 87564, 97247, 12496, 62047, 28625, 55418, 49610,
        40453, 17012, 73498, 33460, 2475, 47640, 67362),
    ('scale', 756): (92131, 92196, 13284, 54043, 17255, 74040, 9067, 644, 2976, 59219, 81925, 97888, 48701),
    ('scale', 864): (57557, 83220, 74581, 28577, 93988, 6180, 47106, 20720, 36876, 69244, 53305, 86823, 99939,
        51073, 68461, 49579, 6415, 56617, 1017, 93493, 34328, 28382, 7296, 7487, 20589, 41486, 98203, 13089),
    ('scale', 972): (14845, 52144, 20412, 79847, 19149, 98988, 12222, 27952, 22134, 59692, 58927, 4928, 66338,
        54934, 41978, 71650),
    ('scale', 1080): (86476, 49516, 5129, 1710, 97629, 48808, 22623, 21675, 96869, 3335, 99161, 49936, 65924,
        28459, 77912, 95138, 71536, 93366),
}


def _parts(size):
    width, split, turn = size
    passes = -(-max(split, width - split)//turn)
    samples = turn*SAMPLES//width                   # a multiple of 8

    def part(name, write, *args, passes=1, step=None):
        code = Code()
        write(code, *args)
        finish(code)
        return Part(name, code, SEEDS.get((name, width), SEEDS.get((name, 0), 0)), passes, step or {})

    def rows(name, source, target):
        if width != 864:
            return [part(name, ordered, size, source, target)]
        # Its other routines are long, and all must fit the program cache. The left half may write too much.
        count = width - split + 31 >> 5
        most = (count - 1)//4*4
        return [part(name + " left", left_half, size, source, target, 4, passes=-(-split//128), step={2: 256, 4: 128}),
                part(name + " right", right_half, size, source, target, 0, 4, passes=most//4, step={3: 256, 5: 128}),
                part(name + " end", right_half, size, source, target, most, count - most)]

    old = draw.routines()
    yield "split", old["split"]
    # One chunk earlier than in xc_line_draw.py: unit 1 starts up to three samples before its first chunk.
    yield "level", [part("level", draw.level, 4, -1, passes=7, step={3: 256, 6: 256})]
    yield "scale", [part("scale", scale, size, passes=passes, step={3: 8*samples, 7: 2*turn})]
    yield "luma rows", rows("luma rows", LUMA, LINE)
    for name in ("mix", "box", "tint"):
        yield name, old[name]
    yield "color", [part("color", color, size, passes=passes, step={3: 8*samples, 2: 2*turn, 4: 2*turn, 6: 2*turn})]
    yield "colour rows", rows("colour rows", COLOR, LINE_UV)
    yield "between", [part("between", between, 3, passes=WIDE//192, step={b: 192 for b in (2, 3, 4, 6)})]
    yield "keep", [part("keep", keep, 3, passes=WIDE//192, step={b: 192 for b in (2, 3, 4, 5)})]


@lru_cache(None)
def routines(k):
    return dict(_parts(SIZES[k]))


@lru_cache(None)
def assemble(k):
    """Return ({name: (code, first offset of r0 to r7)}, table) for a size."""
    table = Table()
    return {n: build(parts, table) for n, parts in routines(k).items()}, table.bytes()


def blank():
    """What the data memory holds before the first line, from STATE to the end of the finished rows."""
    out = bytearray(b"\x80"*(64*ROWS)) + bytes(6*ROOM)
    for at in (LINE_UV, BEFORE_UV):
        out[at - STATE:at - STATE + ROOM] = b"\x80"*ROOM
    return bytes(out)
