# SPDX-License-Identifier: GPL-2.0-only
"""Run the live loop in a small interpreter against a simulated radio."""
from random import Random
import re
import struct
import unittest

import xc_bench_stub as stub
import xc_live_stub as live
from xc_budget import count
from xc_dma_stub import LOAD_HALF, branch_if
from xc_idle_stub import DONE, INTERRUPTS_OFF, INTERRUPTS_ON, LOOPS, STOP

AT, KERNEL = 0x11EF2000, 0x11E60000
RING, RING_END = live.IQ_RING
CHUNK_US = 1000 / 120
SLOTS, SLOT = 3, 120
# Assumed times. Loads outside DTCM wait for the bus.
PACKET, EXTERNAL, KERNEL_US = 0.00232, 0.2, 5.7


MARK = 0x5EC02D00             # samples of the second ring, in this simulation
POINTERS = stub.short_pointers(live.DATA, live.WORK, live.build(True)[2])
BOTH_KERNEL = live.xc_native_sum.build()
BOTH_POINTERS = live.both_pointers(BOTH_KERNEL[2])
BUFFERS = live.BUFFERS
START = BOTH_KERNEL[2][0]       # the kernel begins to read there in a buffer
# The time of the kernel above, by the packets of both.
BOTH_US = KERNEL_US * count(BOTH_KERNEL[0])["packets"] / count(live.build(True)[0])["packets"]


class Radio:
    """Writes numbered chunks. Every period it stops, then starts at chunk 0."""

    def __init__(self, seed, period=20000, pause=3000, begin=None):
        rng = Random(seed)
        self.words, self.serial = {}, {}
        self.log, self.now_at = [], 0
        start = rng.uniform(-period, 0) if begin is None else begin
        serial = 0
        while start < 400000:
            # The active part varies, so it can end anywhere in the ring.
            for k in range(int((period - pause) / CHUNK_US) - rng.randrange(360)):
                self.log.append((start + k*CHUNK_US, k % (SLOTS*SLOT), serial, k == 0))
                serial += 1
            start += period
        self.first = {entry[2] for entry in self.log if entry[3]}
        self.chance = Random(seed + 1)

    def run_to(self, now):
        while self.now_at < len(self.log) and self.log[self.now_at][0] <= now:
            _, chunk, serial, _ = self.log[self.now_at]
            old = self.words.get(chunk)
            # Sometimes a chunk starts with the same sample as a lap ago.
            repeat = old is not None and self.chance.random() < 0.01
            self.words[chunk] = old if repeat else serial * 2654435761 & 0xFFFFFFFF
            self.serial[chunk] = serial
            self.now_at += 1

    @property
    def writing(self):
        return self.log[self.now_at - 1][2] if self.now_at else -1


class Core:
    def __init__(self, raw, radio, load=0.215, seed=0, stop_at=None):
        self.code = {}
        for at in range(0, len(raw), 16):
            line = raw[at:at+16][::-1]
            for half in (0, 8):
                self.code[AT + at + half] = line[half:half+8]
        self.radio, self.memory = radio, {STOP: 0}
        self.message_at, self.r, self.a = 1e12, [0]*8, [0]*16
        self.first_word = {}
        self.both, self.buffer, self.ahead = False, {}, 0
        self.hold = lambda now: 1       # what Linux writes in HOLD
        self.now, self.masked, self.modes = 0.0, False, 0
        self.stop_at, self.records, self.kernels = stop_at, [], 0
        self.source, self.head, self.clear_until = *live.RECORDS["q14"], 0
        self.load_share, self.rng = load, Random(seed)
        self.burst_at = self.next_burst(0)
        self.dma, self.iq, self.header, self.late = None, None, {}, 0
        self.longest_mask, self.mask_from, self.busy = 0, 0, 0
        self.dma_to, self.torn_in = 0, {}
        self.headers, self.done = [{} for _ in range(live.GROUP)], []
        self.worked = False

    def search(self, resets=()):
        """Stock work as measured: a message per ms, 21 to collect, 10 to search."""
        self.burst_at, self.next_burst = 1e12, lambda now: 1e12
        self.memory[live.SEARCH] = 4 << 16
        self.message_at, self.resets, self.written = 500, list(resets), []

    def message(self):
        self.message_at += 1000
        if self.resets and self.now >= self.resets[0]:
            self.resets.pop(0)
            self.memory[live.SEARCH] = 4 << 16
        state, count = divmod(self.memory[live.SEARCH], 65536)
        self.now += {4: 8, 5: 815, 2: 11}.get(state, 8)
        count += state in (4, 5)
        if (state, count) in ((4, 21), (5, 10)):
            state, count = 9 - state, 0
        self.memory[live.SEARCH] = state << 16 | count

    def sample(self, serial, offset):
        """What the chunk holds there. The first word is the one that the loop watches."""
        return serial*1024 + offset if offset else self.first_word[serial]

    def next_burst(self, now):
        if not self.load_share:
            return 1e12
        return now + 828 * (1/self.load_share - 1) * self.rng.uniform(0.7, 1.3)

    def read(self, address):
        if RING <= address < RING_END:
            self.now += EXTERNAL
            self.radio.run_to(self.now)
            assert (address - RING) % 1024 == 0
            return self.radio.words.get((address - RING)//1024, 0)
        if address == live.TIMER:
            self.now += EXTERNAL
            return int(self.now * 100) & 0xFFFFFFFF
        if address == STOP:
            self.now += EXTERNAL
            return int(self.stop_at is not None and self.now >= self.stop_at)
        if address == live.RING_2 + 64 and self.both:
            assert self.buffer[address][2]
            return self.buffer[address][1]
        if self.both and any(b <= address < b + live.CHUNK for b in BUFFERS):
            base = max(b for b in BUFFERS if b <= address)
            serial, word, _ = self.buffer[base]
            assert self.dma_to != base or self.dma is None, "read while it is copied"
            self.first_word[serial] = word
            return self.sample(serial, address - base)
        if live.IQ <= address < live.IQ + live.CHUNK:
            assert self.dma is None or address == live.IQ
            self.first_word[self.iq[0]] = self.iq[1]
            return self.sample(self.iq[0], address - live.IQ)
        if address == live.HOLD:
            self.now += EXTERNAL
            return self.hold(self.now)
        if address == live.WATCH:       # Linux clears it until it goes away
            self.now += EXTERNAL
            return 0 if self.now < self.clear_until else self.memory.get(address, 0)
        if address == live.PARKED:
            self.now += EXTERNAL
            return self.memory[address]     # the loop must have cleared it
        assert live.SAVED <= address < live.SAVED + 4*live.CHUNKS + 12*self.both, hex(address)
        return self.memory.get(address, 0)

    def write(self, address, value):
        if self.both and live.RECORDS_AT <= address < live.record_at(live.GROUP):
            turn, at = divmod(address - live.RECORDS_AT, 96)
            assert at >= 64
            self.headers[turn][at - 64] = value
            return
        if self.head <= address < self.head + 32:
            self.header[address - self.head] = value
            return
        if self.both and address == LOOPS:      # only what has arrived
            assert self.dma is None and value == len(self.records) + 1
        if address == live.SEARCH:
            assert self.masked
            self.written.append((self.memory[address] >> 16, value, self.now))
        assert (live.SAVED <= address < live.SAVED + 4*live.CHUNKS + 12*self.both
                or address in (LOOPS, DONE, live.WATCH, live.PARKED, live.SEARCH)), hex(address)
        self.memory[address] = value

    def start(self):
        assert self.masked and self.dma is None, "the DMA was not ready"
        target, source, size = self.r[0], self.r[1], self.a[0]
        self.dma_to = target
        if self.both and target in (*BUFFERS, live.RING_2 + 64):
            second = target == live.RING_2 + 64
            source -= live.SECOND * second
            assert size == 1024 and RING <= source <= RING_END - 1024
            chunk = (source - RING)//1024
            self.radio.run_to(self.now)
            before = self.radio.serial.get(chunk)
            self.radio.run_to(self.now + 0.59)
            torn = before != self.radio.serial.get(chunk) or self.radio.writing == before
            self.buffer[target] = before, self.radio.words.get(chunk, 0) ^ MARK*second, True
            self.torn_in[target] = torn
            self.dma = self.now + 0.59
        elif target == live.IQ:
            assert size == 1024 and RING <= source <= RING_END - 1024
            chunk = (source - RING)//1024
            self.radio.run_to(self.now)
            before = self.radio.serial.get(chunk)
            self.radio.run_to(self.now + 0.59)
            # Neither still being written nor changed during the copy.
            self.torn = (before != self.radio.serial.get(chunk)
                         or self.radio.writing == before)
            self.iq = (before, self.radio.words.get(chunk, 0))
            self.dma = self.now + 0.59
        else:
            if self.both:
                assert (source, size) == (live.RECORDS_AT, 96*live.GROUP)
                assert len(self.done) == live.GROUP
                for n, record in enumerate(self.done):
                    self.records.append((target + 96*n, *record))
                self.done = []
                self.dma = self.now + 0.38 + 288/1700       # one start, and three more records at 1.7 GB/s
                self.busy += self.dma - self.now
                return
            assert (source, size) == (self.source, self.head + 32 - self.source)
            assert live.OUT <= target and target + size <= live.OUT + live.OUT_SIZE
            self.records.append((target, self.iq[0], self.torn, dict(self.header)))
            self.busy += self.now + 0.38 - self.mask_from
            self.dma = self.now + 0.38

    def call(self, target):
        if target == live.WAIT:
            self.now = max(self.now + 4*PACKET, self.dma or 0)
            self.dma = None
        elif target == live.START:
            self.start()
        else:
            assert target == KERNEL and self.masked and (self.dma is None or self.both)
            assert self.modes == 8, "modes not set before the kernel"
            if self.both:
                turn = len(self.done)
                assert self.r[1:4] + self.r[5:] == BOTH_POINTERS[1:4] + BOTH_POINTERS[5:]
                buffer = self.r[0] - START
                assert (buffer, self.r[4]) == (BUFFERS[turn % 2], live.record_at(turn))
                assert self.dma_to in BUFFERS and self.dma_to != buffer, "the copy goes where the kernel reads"
                self.iq, other = self.buffer[buffer], self.buffer[live.RING_2 + 64]
                assert self.iq[0] == other[0], "two different chunks"
                self.torn = self.torn_in[buffer] or self.torn_in[live.RING_2 + 64]
                header = dict(self.headers[turn])
                assert header[24] == other[1]
                self.done.append((self.iq[0], self.torn, header))
                self.worked = True
                self.now += BOTH_US
            else:
                assert self.r == POINTERS
                self.now += KERNEL_US
            self.kernels += 1
            self.modes = 0
        # Calls may change every scalar register and a0 to a7.
        self.r, self.a[:8] = [0xBAD]*8, [0xBAD]*8

    def run(self, steps=60_000_000):
        nop, modes = stub.NOP*4, [(stub.NOP*4 + m)[-8:] for m in stub.cells(stub.MODES)]
        off, on = (bytes.fromhex(x).rjust(8, b"?") for x in (INTERRUPTS_OFF, INTERRUPTS_ON))
        off, on = (stub.NOP*2 + x[-4:] for x in (off, on))
        decoded, pc, flag = {}, AT, False
        for raw in set(self.code.values()):
            decoded[raw] = [(packets, decode(one, nop, modes, off, on)) for packets, one in split(raw)]
        for _ in range(steps):
            if not self.masked and self.now >= self.burst_at:
                self.now += 828
                self.burst_at = self.next_burst(self.now)
            if not self.masked and self.now >= self.message_at:
                self.message()
            cell = decoded[self.code[pc]]
            pc += 8
            for packets, (kind, *x) in cell:
                self.now += packets*PACKET
                if kind == "mov":
                    self.r[x[0]] = x[1]
                elif kind == "add":
                    self.r[x[2]] = (self.r[x[0]] + self.r[x[1]]) & 0xFFFFFFFF
                elif kind == "get":
                    self.r[x[1]] = self.a[x[0]]
                elif kind == "put":
                    self.a[x[1]] = self.r[x[0]]
                elif kind == "load":
                    self.r[x[1]] = self.read(self.r[x[0]])
                elif kind == "half":
                    assert self.r[7] == live.SEARCH + 2
                    # The upper half of the register keeps what it had.
                    self.r[2] = self.r[2] & 0xFFFF0000 | self.memory[live.SEARCH] >> 16
                elif kind == "store":
                    self.write(self.r[x[1]], self.r[x[0]])
                elif kind == "compare":
                    flag = (self.r[x[0]] == self.r[x[1]]) == x[2]
                elif kind == "mode":
                    self.modes += 1
                elif kind == "off":
                    self.masked, self.mask_from = True, self.now
                elif kind == "on":
                    self.masked = False
                    if self.worked:
                        self.busy, self.worked = self.busy + self.now - self.mask_from, False
                    self.longest_mask = max(self.longest_mask, self.now - self.mask_from)
                elif kind == "call":
                    self.call(x[0])
                elif kind == "branch" and flag or kind == "jump":
                    if not AT <= x[0] < AT + 8*len(self.code):
                        assert not self.masked and self.dma is None
                        return x[0]
                    pc = x[0]
        raise AssertionError("the loop did not end")


def split(cell):
    """[(packets, instruction at the end of 8 bytes)]: several short ones may share 8 bytes."""
    out, at, nops = [], 0, 0
    while at < 8:
        head = cell[at:at+2]
        if head == stub.NOP:
            at, nops = at + 2, nops + 1
            continue
        size = 8 if head[:1] == b"\xf8" else 2 if head[0] in (0x0F, *range(0x40, 0x60)) else 4
        assert at + size <= 8, "an instruction crosses 8 bytes"
        out.append((nops + 1, (stub.NOP*4 + cell[at:at+size])[-8:]))
        at, nops = at + size, 0
    if nops:
        out.append((nops, stub.NOP*4))
    return out


def decode(raw, nop, modes, off, on):
    if raw == nop:
        return ("nop",)
    if raw == off:
        return ("off",)
    if raw == on:
        return ("on",)
    if raw in modes:
        return ("mode",)
    if raw == nop[:4] + bytes.fromhex(LOAD_HALF):
        return ("half",)
    for register in range(8):
        # mov is the only instruction with this shape.
        got = MOV[register].fullmatch(raw)
        if got:
            value = unmov(raw, register)
            return "mov", register, value
    h = struct.unpack(">4H", raw)
    if h[0] == 0xF800 and h[2] >> 8 == 0x9B:
        target = h[1] << 15 | (h[2] & 31) << 10 | h[3] >> 6
        if raw == branch_if(target):
            return "branch", target
        if raw == stub.jump(target):
            return "jump", target
        if raw == stub.jump(target, call=True):
            return "call", target
    if h[2] == 0xB3C8:
        x = h[3] & 31, h[3] >> 5 & 31, h[3] >> 10
        if raw[-4:] == live.add(*x):
            return ("add", *x)
    if h[2] == 0xB3A8:
        for same in (True, False):
            x = h[3] & 7, h[3] >> 5 & 7, same
            if raw[-4:] == live.compare(*x):
                return ("compare", *x)
    if h[2] == 0x8DF0:
        return "put", h[3] & 7, h[3] >> 8
    if raw[:6] == nop[:6]:
        for x in range(8):
            for y in range(16):
                if raw[-2:] == live.get(y, x):
                    return "get", y, x
                if y < 8 and raw[-2:] == live.load(x, y):
                    return "load", x, y
                if y < 8 and raw[-2:] == live.store(y, x):
                    return "store", y, x
    raise AssertionError("unknown instruction " + raw.hex())


VALUES = {}


def remember(value, register, mov=stub.mov):
    raw = mov(value, register)
    VALUES[(stub.NOP*4 + raw)[-8:]] = value, register
    return raw


class _Match:
    def __init__(self, register):
        self.register = register

    def fullmatch(self, raw):
        return VALUES.get(raw, (None, None))[1] == self.register


MOV = [_Match(r) for r in range(8)]


def unmov(raw, register):
    return VALUES[raw][0]


def image(limit, record="q14", park=False, both=False):
    live.mov = remember         # note every constant the generator uses
    try:
        return live.loop(AT, KERNEL, limit, record, park, both)
    finally:
        live.mov = stub.mov


class Follow(unittest.TestCase):
    def check(self, core, radio, limit=None):
        """Records are complete chunks, in order. Return how many were skipped."""
        records = core.records
        if limit:
            self.assertEqual(len(records), limit)
        size = core.head + 32 - core.source
        skipped = []
        for k, (target, serial, torn, header) in enumerate(records):
            self.assertEqual(target, live.OUT + k % live.STREAM * size)
            self.assertFalse(torn, f"record {k}")
            self.assertEqual(header[12], k)
            self.assertEqual(header[8], int(serial in radio.first and k > 0))
            for n, offset in enumerate(live.LEVELS):    # of this chunk, not another
                self.assertEqual(header[16 + 4*n], core.sample(serial, offset))
        for (_, a, *_), (_, b, *_) in zip(records, records[1:]):
            if b != a + 1:
                self.assertGreater(b, a)
                skipped.append((b, b - a - 1))
        self.assertEqual(core.memory[DONE], 1)
        if core.both:       # at the end, up to one round is lost and one is not told
            self.assertIn(len(records) + 1 - core.memory[LOOPS], (0, live.GROUP))
            self.assertEqual(core.kernels, len(records) + len(core.done))
        else:
            self.assertEqual(core.memory[LOOPS], len(records))
            self.assertEqual(core.kernels, len(records))
        return skipped

    def test_follows_the_radio(self):
        raw = image(6000)
        for seed in range(16):
            with self.subTest(seed=seed):
                radio = Radio(seed)
                core = Core(raw, radio, seed=seed)
                self.assertEqual(core.run(), live.WAIT_LOOP[0])
                skipped = self.check(core, radio, 6000)
                # Only the end of each active part: it has no later chunk.
                for serial, count in skipped:
                    self.assertIn(serial, radio.first)
                    self.assertLessEqual(count, live.LAG + 1)
                self.assertGreater(len(skipped), 1)
                self.assertLess(core.busy/6000, 7.0)
                self.assertLess(core.longest_mask, 8.33)

    def test_no_stock_load(self):
        radio = Radio(9)
        core = Core(image(3000), radio, load=0)
        core.run()
        for serial, count in self.check(core, radio, 3000):
            self.assertIn(serial, radio.first)

    def test_stream(self):
        """It goes round in the ring and ends when Linux is gone."""
        names = "STREAM", "MAX_WATCH"
        old = [getattr(live, name) for name in names]
        live.STREAM, live.MAX_WATCH = 1000, 12
        try:
            radio = Radio(5)
            core = Core(image(None, "video"), radio, seed=5)
            core.source, core.head = live.RECORDS["video"]
            core.clear_until = 60000
            self.assertEqual(core.run(), live.WAIT_LOOP[0])
            self.check(core, radio)
            self.assertGreater(len(core.records), 5000)
            self.assertTrue(60000 < core.now < 60000 + 5*20000)
            self.assertLess(core.busy/len(core.records), 7.3)
        finally:
            for name, value in zip(names, old):
                setattr(live, name, value)

    def parked(self, search=4, resets=(), radio=None, park=True, watch=10, hold=None, both=False, **how):
        radio = radio or Radio(5, period=390000, pause=0, begin=0)
        old, live.MAX_WATCH = live.MAX_WATCH, watch
        try:
            core = Core(image(None, "video", park, both), radio, load=0, **how)
        finally:
            live.MAX_WATCH = old
        core.source, core.head = live.RECORDS["video"]
        core.clear_until = 150000
        core.hold = hold or core.hold
        core.both = both
        core.search(resets)
        core.memory[live.SEARCH] = search << 16
        self.assertEqual(core.run(), live.WAIT_LOOP[0])
        return core, self.check(core, radio)

    def test_parks_the_search(self):
        """Nothing is lost, also when the stock code starts the search again."""
        core, skipped = self.parked(resets=(50000, 90000))
        self.assertEqual(skipped, [])
        rest, collect = live.REST << 16, live.COLLECT << 16
        self.assertEqual([w[:2] for w in core.written], [(4, rest)]*3 + [(2, collect)])
        for when, (_, _, wrote) in zip((50000, 90000), core.written[1:]):
            self.assertLess(wrote - when, 3300)       # it looks once a lap
        self.assertEqual(core.memory[live.PARKED], 3)
        self.assertEqual(core.memory[live.SEARCH] >> 16, 4)
        self.assertLess(core.longest_mask, 8.33)
        # Without pauses it still ends when Linux is gone, and when Linux asks.
        self.assertTrue(150000 < core.now < 150000 + 11*3000)
        core, _ = self.parked(stop_at=70000)
        self.assertLess(core.now, 74000)
        self.assertEqual(core.memory[live.SEARCH] >> 16, 4)

    def test_linux_decides(self):
        """It parks only while HOLD is 1, and starts the search again when it is not."""
        rest, collect = live.REST << 16, live.COLLECT << 16
        core, skipped = self.parked(hold=lambda now: int(50000 <= now < 90000))
        self.assertEqual([w[:2] for w in core.written], [(4, rest), (2, collect)])
        parked, freed = (w[2] for w in core.written)
        # At most a lap late, and a search in progress ends first.
        self.assertTrue(50000 < parked < 50000 + 10000 + 3300)
        self.assertTrue(90000 < freed < 90000 + 3300)
        self.assertEqual(core.memory[live.PARKED], 0)
        self.assertNotEqual(core.memory[live.SEARCH] >> 16, 2)
        self.assertLess(core.longest_mask, 8.33)
        times = {serial: at for at, _, serial, _ in core.radio.log}
        self.assertTrue(skipped)
        for serial, _ in skipped:
            self.assertFalse(parked + 500 < times[serial] < freed)
        for other in (0, 2, 0xFFFFFFFF):        # any other value means no
            core, _ = self.parked(hold=lambda now: other)
            self.assertEqual(core.written, [])

    def test_both_rings(self):
        """The same chunk of both rings, nothing lost, and a little less time than a chunk lasts."""
        core, skipped = self.parked(both=True, resets=(50000, 90000))
        self.assertEqual(skipped, [])
        # A chunk lasts 8.33. Longer with interrupts off is made up for by LAG_BOTH.
        self.assertLess(core.busy/len(core.records), 6.05)
        self.assertLess(core.longest_mask, 7.3)

    def test_both_rings_with_pauses(self):
        """A chunk that was copied ahead before a pause is not used after it."""
        for seed in range(4):
            radio = Radio(seed)
            _, skipped = self.parked(radio=radio, both=True)
            for serial, count in skipped[3:]:
                self.assertIn(serial, radio.first)
                self.assertLessEqual(count, live.LAG_BOTH + 1)

    def test_a_later_rest_is_not_ours(self):
        """After letting go, a rest that the stock code chose stays."""
        radio, cores, done = Radio(5, period=390000, pause=0, begin=0), [], []

        def hold(now):
            if now > 100000 and not done:
                done.append(1)
                cores[0].memory[live.SEARCH] = live.REST << 16
            return int(now < 50000)

        class Seen(Core):
            def __init__(self, *args, **how):
                super().__init__(*args, **how)
                cores.append(self)
        old, globals()["Core"] = Core, Seen
        try:
            core, _ = self.parked(hold=hold, radio=radio)
        finally:
            globals()["Core"] = old
        self.assertEqual(len(core.written), 2)
        self.assertEqual(core.memory[live.SEARCH] >> 16, 2)

    def test_the_search_is_what_loses(self):
        core, skipped = self.parked(park=False)
        self.assertGreater(sum(n for _, n in skipped), len(core.records)//10)
        self.assertEqual(core.written, [])

    def test_parks_with_radio_pauses(self):
        radio = Radio(7)
        _, skipped = self.parked(search=5, radio=radio)
        for serial, count in skipped[3:]:       # it waits for the end of a search
            self.assertIn(serial, radio.first)

    def test_leaves_other_states_alone(self):
        for state in (2, 9):        # a rest that is not ours, a link found
            core, _ = self.parked(search=state)
            self.assertEqual((core.written, core.memory[live.PARKED]), ([], 0))
            self.assertEqual(core.memory[live.SEARCH] >> 16, state)

    def test_watchdog_time(self):
        self.assertTrue(2.2e6 < live.MAX_WATCH*live.CHUNKS*CHUNK_US < 2.8e6)

    def test_stops_when_linux_asks(self):
        for when in (0, 500, 30000):
            radio = Radio(3)
            core = Core(image(6000), radio, stop_at=when)
            self.assertEqual(core.run(), live.WAIT_LOOP[0])
            self.check(core, radio)
            # When behind, it asks only in the next pause of the radio.
            self.assertLess(core.now, when + 25000)

    def test_the_table_leaves_the_buffers_alone(self):
        """It is loaded once, and the radio's samples, the state and the video come after it."""
        table = BOTH_KERNEL[1].ljust(stub.SHORT_SIZE, b"\0")
        iq, state, video = (stub.SHORT[k] for k in (0, 5, 4))
        self.assertEqual(max(iq + 1024, state + 512, video), video)
        self.assertFalse(any(table[iq:video + 96]))
        self.assertLessEqual(len(BOTH_KERNEL[1]), live.HEADER - live.DATA)

    def test_packed_order(self):
        """Packed instructions move, but never before what they need, and memory stays in order."""
        c = live.Code(AT, {}, True)
        c.add(live.load(3, 2), live.store(2, 1), stub.mov(7, 2), live.add(5, 6, 5), stub.mov(9, 5), live.load(4, 6))
        c.flush()
        c.fill(8)
        order, now, at = [], 0, {}
        for k in range(0, len(c.raw), 8):
            for packets, one in split(c.raw[k:k+8]):
                now += packets
                order.append(one.replace(stub.NOP, b""))
                at[order[-1]] = now
        first, then = live.load(3, 2), live.store(2, 1)
        self.assertGreaterEqual(at[then] - at[first], live.READY["load"])
        self.assertGreaterEqual(at[stub.mov(7, 2)] - at[then], 4)
        self.assertGreaterEqual(at[live.load(4, 6)] - at[then], 4)
        self.assertGreater(at[stub.mov(9, 5)], at[live.add(5, 6, 5)])

    def test_ends_without_a_radio(self):
        polls, live.MAX_POLLS = live.MAX_POLLS, 500
        try:
            raw = image(100)
        finally:
            live.MAX_POLLS = polls
        core = Core(raw, Radio(0, begin=1e9))
        self.assertEqual(core.run(), live.WAIT_LOOP[0])
        self.assertEqual(core.memory[DONE], 1)
        self.assertEqual(core.records, [])


class Timing(unittest.TestCase):
    # Shortest distances in packets with many uses in the stock code.
    STOCK = {"load": 5, "half": 5, "put": 5, "get": 2, "mov": 2, "add": 3, "compare": 1}

    def test_results_are_ready(self):
        """The core has no interlocks: walk the image and check every read."""
        for raw in (image(1000), image(None, "video"), image(None, "video", True),
                    image(None, "video", True, True)):
            self.walk(raw)

    def walk(self, raw):
        code = b"".join(raw[i:i+16][::-1] for i in range(0, len(raw), 16))
        modes = [(stub.NOP*4 + m)[-8:] for m in stub.cells(stub.MODES)]
        off, on = ((stub.NOP*4 + bytes.fromhex(x))[-8:]
                   for x in (INTERRUPTS_OFF, INTERRUPTS_ON))
        now, made, checked = 0, {}, 0
        for at in range(0, len(code), 8):
          for packets, one in split(code[at:at+8]):
            kind, *x = decode(one, stub.NOP*4, modes, off, on)
            now += packets
            if kind == "nop":
                continue
            reads, writes = {
                "mov": lambda: ([], [("r", x[0])]),
                "add": lambda: ([("r", x[0]), ("r", x[1])], [("r", x[2])]),
                "get": lambda: ([("a", x[0])], [("r", x[1])]),
                "put": lambda: ([("r", x[0])], [("a", x[1])]),
                "load": lambda: ([("r", x[0])], [("r", x[1])]),
                "half": lambda: ([("r", 7)], [("r", 2)]),
                "store": lambda: ([("r", x[0]), ("r", x[1])], []),
                "compare": lambda: ([("r", x[0]), ("r", x[1])], ["flag"]),
                # Across a branch or a call, everything must be ready.
                "branch": lambda: (list(made), []),
                "jump": lambda: (list(made), []),
                "call": lambda: (list(made), []),
            }.get(kind, lambda: ([], []))()
            for name in reads:
                if name in made:
                    when, producer = made[name]
                    self.assertGreaterEqual(now - when, self.STOCK[producer],
                                            f"{name} at 0x{AT + at:X}")
                    checked += 1
            made.update((name, (now, kind)) for name in writes)
        self.assertGreater(checked, 500)


class Layout(unittest.TestCase):
    def test_uses_only_free_memory(self):
        # The canary word and the frame of the idle task stay untouched.
        self.assertGreaterEqual(live.SAVED, 0x7AE38 + 4)
        self.assertLess(live.SAVED + 4*live.CHUNKS, 0x7B6E0 - 256)
        self.assertLessEqual(live.END, 0x78480)
        self.assertEqual(live.RECORDS["q14"][1], live.RECORDS["q14"][0] + 128)
        # Gaps found in the stock map. Not watched on the goggles yet.
        self.assertGreaterEqual(live.RING_2, 0x7BDE0)
        self.assertLessEqual(live.BOTH_END, 0x7C800)
        self.assertTrue(0x2BF40 <= live.ROWS_2 < live.ROWS_2 + 1056 <= 0x2C400)
        self.assertEqual([x % 32 for x in (live.RING_2, live.IQ_AGAIN, live.ROWS_2)], [0]*3)
        for start, header in live.RECORDS.values():
            self.assertEqual((start % 32, header % 32), (0, 0))
        self.assertLess(max(live.LEVELS), live.CHUNK)
        # The video header lies between the video and the q14 output.
        self.assertLessEqual(live.RECORDS["video"][1] + 32, live.RECORDS["q14"][0])
        self.assertLessEqual(live.OUT + 96*live.STREAM, live.OUT + live.OUT_SIZE)
        self.assertEqual(RING_END - RING, live.CHUNKS*live.CHUNK)

    def test_limits(self):
        most = live.OUT_SIZE // (live.END - live.IQ)
        live.loop(AT, KERNEL, most, "full")
        for bad in (0, most + 1):
            with self.assertRaises(ValueError):
                live.loop(AT, KERNEL, bad, "full")
        with self.assertRaises(ValueError):         # cache places of the kernel
            live.loop(0x11ED9000, KERNEL, 10)
        with self.assertRaises(ValueError):
            live.loop(0x23200, KERNEL, 10)
        with self.assertRaises(ValueError):
            live.loop(AT, KERNEL, None, "full")
        with self.assertRaises(ValueError):         # must end when Linux is gone
            live.loop(AT, KERNEL, 10, park=True)


if __name__ == "__main__":
    unittest.main()
