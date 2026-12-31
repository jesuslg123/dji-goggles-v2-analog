# SPDX-License-Identifier: GPL-2.0-only
"""Build the live IQ loop for the XC4500 #0 idle task.

It follows the radio's IQ ring, copies each chunk by DMA, runs the kernel and
sends one record per chunk to shared DDR. The hook of xc_idle_stub.py starts it.

The ring has no write pointer. The loop keeps the first word of every chunk from
the last lap, and a chunk is complete when a later chunk's first word changes.
When nothing changes for a while the radio is in a pause, and it will start again
at chunk 0. The loop then goes back there and waits. First it reads again the words
of chunks that were written but not used, or the next lap would take them for new
ones. For the same reason the loop starts at the start of a lap, and starts over if
the stock code held it up there.

Only reads the ring. Only writes files. It ends by itself after a number of
chunks, or of empty polls in a row. With --stream it has no limit of chunks: records go
round in a ring that include/xc_feed.h reads, and it ends when Linux stops clearing
WATCH.

Each record also carries two IQ samples of its chunk, so that Linux can tell the level.

--park also keeps the stock link search in its state that does no work, so that it does
not take the core or stop the radio. That freezes the radio's gain, so Linux decides
when (include/xc_park.h): only while HOLD is 1. Once a lap the loop writes that state
again if the stock code left it, or starts the search again if HOLD is no longer 1. It
also starts the search again when it ends.

--both adds the radio's second ring, which fills in step with the first (xc_native_sum.py).
There is no time to wait for two more copies, so the first ring's next chunk is copied while
the kernel runs, into the buffer that the kernel does not read. For that, one more chunk
must be complete: LAG_BOTH. The code of a chunk is there GROUP times, with the addresses of
its buffer and record fixed, and the records go out GROUP at a time. Linux hears of
them once they have arrived. The followed words, the levels and the header stay those of the first ring.
"""
import argparse
from pathlib import Path
import struct

import xc_native_sum
import xc_bench_stub as stub
from xc_bench_stub import cells, jump, mov
from xc_dma_stub import IQ_RING, LOAD_HALF, START, WAIT, branch_if
from xc_idle_stub import (DONE, INTERRUPTS_OFF, INTERRUPTS_ON, LOOPS, STOP, WAIT_LOOP,
                          check_cache, hook)
from xc_native_short import build
from xc_packets import NOP

CHUNKS, CHUNK = 360, 1024
LAG = 2                     # chunk j is read once chunk j+LAG has begun
LAG_BOTH = 3                # with --both: chunk j+1 is read too
PAUSE_POLLS = 150           # in a row: over 30 us, a chunk takes 8.3 us
LOOK = 4                    # later chunks also watched: a sample can repeat
# To start: read all words once the radio is past SYNC, wait for a new lap, read
# the words from REFILL on again. All is well if the radio is not at LATE yet.
SYNC, REFILL, LATE = 180, 128, 100
TIMER = 0xFA807004          # radio timer, read by the stock event log
WORK, DATA = 0x25580, 0x77000
SAVED = 0x7AE40             # first words: unused end of the idle task's stack
OUT = 0x0B6E0000
OUT_SIZE = 0x0BBD9000 - OUT
IQ, HEADER = DATA + stub.SHORT[0], DATA + 0x1400
END = HEADER + 32
VIDEO = DATA + stub.SHORT[4]
# What a record holds, as (first byte, header): q14 and header, everything the kernel
# read and wrote, or the 8-bit video.
RECORDS = {"q14": (DATA + stub.SHORT[7], HEADER), "full": (IQ, HEADER),
           "video": (VIDEO, VIDEO + 64)}
STREAM = 32768              # records in the ring of --stream
WATCH = STOP + 12           # laps and pauses since Linux cleared it
MAX_WATCH = 850             # about 2.6 s: a lap takes 3 ms
PARKED = WATCH + 4          # times --park wrote the state since it last let go
HOLD = PARKED + 4           # Linux writes 1: the search may be parked
LEVELS = 0, 512             # bytes in a chunk: the samples that go into the header
# The stock link search: its state is the upper half of this word, a count the lower.
SEARCH, COLLECT, REST = 0x142A0, 4, 2
SECOND = 0x5A000            # from a chunk to its pair in the second ring
GROUP = 4                   # records sent together: a copy takes 0.38 us, nearly all of it to start
RING_2 = 0x7BE00            # memory of the kernel's r7, then a second buffer for the first ring's IQ
IQ_AGAIN = RING_2 + xc_native_sum.SECOND_SIZE + 32
BOTH_END = IQ_AGAIN + CHUNK + 96*GROUP + 32
ROWS_2 = WORK + xc_native_sum.ROWS_2
BUFFERS = IQ, IQ_AGAIN      # of the first ring, in turns
RECORDS_AT = IQ_AGAIN + CHUNK           # where they wait
AHEAD = SAVED + 4*CHUNKS    # address of the chunk that was copied ahead, or 0
MAX_POLLS = 1_000_000       # in a row

# State that survives the kernel and the stock DMA routines, in a8 to a15.
RING_J, SAVED_J, RING_K, SAVED_K, TARGET, COUNT, FLAG, POLLS = range(8, 16)


def add(a, b, d):
    return struct.pack(">2H", 0xB3C8, d << 10 | b << 5 | a)     # SC.adds ra,rb,rd


def get(a, r):
    return struct.pack(">H", 0x0F00 | r << 4 | a)               # SC.mov aA,rR


def put(r, a):
    return struct.pack(">2H", 0x8DF0, a << 8 | r)               # S.mov rR,aA


def load(pointer, r):
    return struct.pack(">H", 0x4000 | pointer << 3 | r)         # LS0.ld{dw}


def compare(a, b, same):
    return struct.pack(">2H", 0xB3A8, (0x1000 if same else 0x5000) | b << 5 | a)


def store(r, pointer):
    return stub.store(r, pointer)


# Packets from an instruction to the first one that may use its result. There are no
# interlocks. The stock code uses 4 or 5, 4 or 5, 1 to 3, and 1.
READY = {"load": 6, "put": 6, "scalar": 4, "flag": 3}


def effect(raw):
    """Return (kind, registers written, registers read)."""
    top = raw[-4:-2]
    word = int.from_bytes(raw[-2:], "big")
    if len(raw) == 8:
        if top in (b"\xb3\xb4", b"\xb3\xb5"):
            return "scalar", {f"r{word & 7}"}, set()
        return "branch", set(), set()
    if len(raw) == 2:
        pointer, value = f"r{word >> 3 & 7}", f"r{word & 7}"
        if word >> 8 == 0x0F:
            return "scalar", {f"r{word >> 4 & 15}"}, {f"a{word & 15}"}
        if raw == load(word >> 3 & 7, word & 7):
            return "load", {value}, {pointer}
        if raw == store(word & 7, word >> 3 & 7):
            return "store", set(), {pointer, value}
    elif raw == bytes.fromhex(LOAD_HALF):
        return "load", {"r2"}, {"r7"}
    elif top == b"\xb3\xc8":
        return "scalar", {f"r{word >> 10}"}, {f"r{word & 31}", f"r{word >> 5 & 31}"}
    elif top == b"\xb3\xa8":
        return "flag", {"prg0"}, {f"r{word & 7}", f"r{word >> 5 & 7}"}
    elif top == b"\x8d\xf0":
        return "put", {f"a{word >> 8}"}, {f"r{word & 7}"}
    return "other", set(), set()


def follows(a, b):
    """Packets from instruction a to a later b that must stay behind it, 0 if they are independent."""
    (kind, out, used), (kind_2, out_2, used_2) = a, b
    need = 0
    if out & used_2:
        need = READY[kind]
    if out & out_2:
        need = max(need, READY[kind])
    if used & out_2:
        need = max(need, 4 if kind == "store" else 1)   # a store may read its value late
    if kind in ("load", "store") and kind_2 in ("load", "store"):
        need = max(need, 4 if kind == "store" and kind_2 == "load" else 1)     # as they were written
    return need


class Code:
    """Instructions, each at the end of 8 bytes, with labels on 16-byte lines.

    packed: between two labels, branches or calls the instructions may change places, and several go into
    8 bytes. None crosses 8 bytes."""

    def __init__(self, address, labels, packed=False):
        self.address, self.known, self.packed, self.waiting = address, labels, packed, []
        self.raw, self.labels = b"", {}
        self.now, self.ready = 0, {}
        self.turn = None        # (number, how many): labels are of this turn

    def add(self, *packets):
        if not self.packed:
            return self.emit(*packets)
        for raw in packets:
            if effect(raw)[0] in ("branch", "other"):
                self.flush()
                self.emit(raw)
            else:
                self.waiting.append(raw)

    def flush(self):
        """Issue what waits: always the instruction that can go first, and of those the one with most behind it."""
        todo, self.waiting = self.waiting, []
        facts = [effect(raw) for raw in todo]
        after = [[(k, n) for k in range(j + 1, len(todo)) if (n := follows(facts[j], facts[k]))]
                 for j in range(len(todo))]
        height = [0]*len(todo)
        for j in reversed(range(len(todo))):
            height[j] = max((n + height[k] for k, n in after[j]), default=1)
        first = [max([self.ready.get(x, 0) for x in used | out], default=0) for _, out, used in facts]
        left, blocked = set(range(len(todo))), [0]*len(todo)
        for j in left:
            for k, _ in after[j]:
                blocked[k] += 1

        def place(j):
            """NOPs before it: until its inputs are ready, and until it fits in 8 bytes."""
            size, nops = len(todo[j]), max(0, first[j] - self.now - 1)
            while (len(self.raw) + 2*nops) % 8 + size > 8:
                nops += 1
            return nops

        while left:
            j = min((j for j in left if not blocked[j]), key=lambda j: (place(j), -height[j], j))
            nops = place(j)
            self.raw += NOP*nops + todo[j]
            self.now += nops + 1
            self.ready.update((name, self.now + READY[facts[j][0]]) for name in facts[j][1])
            left.remove(j)
            for k, n in after[j]:
                first[k] = max(first[k], self.now + n)
                blocked[k] -= 1

    def fill(self, size):
        while len(self.raw) % size:
            self.raw += NOP
            self.now += 1

    def emit(self, *packets):
        self.fill(8)
        for raw in packets:
            kind, out, used = effect(raw)
            if kind == "branch":
                used = set(self.ready)      # every result must be ready
            step = (8 - len(raw))//2 + 1
            while any(self.ready.get(name, 0) > self.now + step for name in used):
                self.raw += NOP*4
                self.now += 4
            self.raw += (NOP*4 + raw)[-8:]
            self.now += step
            self.ready.update((name, self.now + READY[kind]) for name in out)

    def label(self, name):
        self.flush()
        self.fill(8)
        if len(self.raw) % 16:
            self.raw += NOP*4
        self.labels[self.name(name)] = self.address + len(self.raw)

    def name(self, name, later=0):
        if self.turn is None or name == "leave":
            return name
        return name, (self.turn[0] + later) % self.turn[1]

    def to(self, name, later=0):
        return self.known.get(self.name(name, later), self.address)

    def branch(self, a, b, same, name, later=0):
        """later: turns from this one to the one of the label."""
        self.add(compare(a, b, same), branch_if(self.to(name, later)))

    def go(self, name, later=0):
        self.add(jump(self.to(name, later)))

    def call(self, target):
        self.add(jump(target, call=True))


def search_state(c):
    """Load the state of the stock search into r2. r2 is cleared first: only its lower
    half is sure to be written."""
    c.add(mov(SEARCH + 2, 7), mov(0, 2), bytes.fromhex(LOAD_HALF))


def write(c, kernel, pointers, limit, record, park, both=False):
    """limit: chunks, or None to go on in a ring."""
    ring, end = IQ_RING
    lag = LAG_BOTH if both else LAG
    source, header = RECORDS[record]
    size = header + 32 - source

    def fill(name, first):
        c.add(mov(ring + first*CHUNK, 3), mov(SAVED + 4*first, 1), mov(CHUNK, 5),
              mov(4, 6), mov(end, 4))
        c.label(name)
        c.add(load(3, 2), store(2, 1), add(3, 5, 3), add(1, 6, 1))
        c.branch(3, 4, False, name)

    c.label("start")
    for value, register in ((ring, RING_J), (SAVED, SAVED_J), (ring + lag*CHUNK, RING_K),
                            (SAVED + 4*lag, SAVED_K), (OUT, TARGET), (0, COUNT),
                            (0, FLAG), (0, POLLS)):
        c.add(mov(value, 0), put(0, register))
    if park:
        c.add(mov(PARKED, 3), mov(0, 2), store(2, 3))
    if both:
        c.add(mov(AHEAD, 3), mov(0, 2), store(2, 3))

    def start_search(done):
        """Undo our parking. Interrupts are off. Go to `done` if there is nothing to undo."""
        c.add(mov(PARKED, 3), load(3, 2), mov(0, 4))
        c.branch(2, 4, True, done)
        search_state(c)
        c.add(mov(REST, 4))
        c.branch(2, 4, False, done)
        c.add(mov(SEARCH, 3), mov(COLLECT << 16, 2), store(2, 3))

    def wait(name, chunk):
        c.label(name)
        c.add(mov(ring + chunk*CHUNK, 3), mov(SAVED + 4*chunk, 1), load(3, 2), load(1, 4))
        c.branch(2, 4, False, name + " done")
        c.add(get(POLLS, 2), mov(1, 5), add(2, 5, 2), put(2, POLLS), mov(MAX_POLLS, 4))
        c.branch(2, 4, True, "leave")
        c.add(mov(STOP, 3), mov(0, 4), load(3, 2))
        c.branch(2, 4, True, name)
        c.go("leave")
        c.label(name + " done")

    c.label("sync")
    fill("fill 1", 0)
    wait("wait 1", SYNC)
    fill("fill 2", 0)
    wait("wait 2", lag)
    fill("fill 3", REFILL)
    c.add(mov(ring + LATE*CHUNK, 3), mov(SAVED + 4*LATE, 1), load(3, 2), load(1, 4))
    c.branch(2, 4, False, "sync")

    def chunks(turn):
        """Wait for a chunk and work on it. With --both: for turn 0 to GROUP - 1, else only 0."""
        c.label("poll")
        c.add(get(RING_K, 3), get(SAVED_K, 1), load(3, 2), load(1, 4))
        c.branch(2, 4, False, "ready")
        c.add(mov(CHUNK, 5), mov(4, 6))
        for n in range(LOOK):
            c.add(add(3, 5, 3), add(1, 6, 1), mov(end, 4))
            c.branch(3, 4, False, f"look {n}")
            c.add(mov(ring, 3), mov(SAVED, 1))
            c.label(f"look {n}")
            c.add(load(3, 2), load(1, 4))
            c.branch(2, 4, False, "ready")
        c.add(get(POLLS, 2), mov(1, 5), add(2, 5, 2), put(2, POLLS), mov(PAUSE_POLLS, 4))
        c.branch(2, 4, True, "pause")
        c.add(mov(MAX_POLLS, 4))
        c.branch(2, 4, True, "leave")
        c.label("ask")
        c.add(mov(STOP, 3), mov(0, 4), load(3, 2))
        c.branch(2, 4, True, "poll")
        c.go("leave")

        c.label("pause")
        # Written but not used: chunks j to j+lag.
        c.add(get(RING_J, 3), get(SAVED_J, 1), mov(CHUNK, 5), mov(4, 6), mov(end, 4))
        for k in range(lag + 1):
            c.add(load(3, 2), store(2, 1), add(3, 5, 3), add(1, 6, 1))
            if k < lag:
                c.branch(3, 4, False, f"unused{k}")
                c.add(mov(ring, 3), mov(SAVED, 1))
                c.label(f"unused{k}")
        for value, register in ((ring, RING_J), (SAVED, SAVED_J), (ring + lag*CHUNK, RING_K),
                                (SAVED + 4*lag, SAVED_K), (1, FLAG)):
            c.add(mov(value, 0), put(0, register))
        if both:
            c.add(mov(AHEAD, 3), mov(0, 2), store(2, 3))
        if limit is None:
            c.label("watch")
            c.add(mov(WATCH, 3), mov(1, 5), load(3, 2), add(2, 5, 2), store(2, 3),
                  mov(MAX_WATCH, 4))
            c.branch(2, 4, True, "leave")
        if park:
            c.add(mov(HOLD, 3), load(3, 2), mov(1, 4))
            # Interrupts off: the stock task is not in the middle of a change.
            c.add(*cells(INTERRUPTS_OFF))
            c.branch(2, 4, True, "hold")
            start_search("let go")
            c.label("let go")
            c.add(mov(PARKED, 3), mov(0, 2), store(2, 3))   # a later rest is not ours
            c.go("held")
            c.label("hold")
            search_state(c)
            c.add(mov(COLLECT, 4))
            c.branch(2, 4, False, "held")
            c.add(mov(SEARCH, 3), mov(REST << 16, 2), store(2, 3))
            c.add(mov(PARKED, 3), mov(1, 5), load(3, 2), add(2, 5, 2), store(2, 3))
            c.label("held")
            c.add(*cells(INTERRUPTS_ON))
        c.go("ask")

        c.label("ready")
        c.add(*cells(INTERRUPTS_OFF))
        c.call(WAIT)                                    # the previous record
        if both:
            if turn == 0:   # the records of the last round have arrived. Linux takes one off, as with one ring
                c.add(get(COUNT, 2), mov(1, 5), mov(LOOPS, 3), add(2, 5, 2), store(2, 3))
            c.add(mov(SECOND, 5), get(RING_J, 1), mov(CHUNK, 2), mov(RING_2 + xc_native_sum.IQ_2, 0), put(2, 0), add(1, 5, 1))
            c.call(START)
            c.add(mov(AHEAD, 3), load(3, 2), get(RING_J, 1))
            c.branch(2, 1, True, "ahead")
            c.call(WAIT)
            c.add(mov(BUFFERS[turn % 2], 0), mov(CHUNK, 2), put(2, 0), get(RING_J, 1))
            c.call(START)
            c.call(WAIT)
            c.label("ahead")
        else:
            c.add(mov(IQ, 0), get(RING_J, 1), mov(CHUNK, 2), put(2, 0))
            c.call(START)
        # Bookkeeping, while the chunk is copied.
        c.add(mov(header, 3), get(RING_J, 2), store(2, 3))
        c.add(mov(TIMER, 1), load(1, 2), mov(header + 4, 3), store(2, 3))
        c.add(mov(header + 8, 3), get(FLAG, 2), store(2, 3))
        c.add(mov(header + 12, 3), get(COUNT, 2), store(2, 3))
        c.add(mov(0, 4), put(4, FLAG), put(4, POLLS), mov(1, 5), add(2, 5, 2), put(2, COUNT))
        c.add(mov(CHUNK, 5), mov(4, 6), mov(end, 4))
        c.add(get(RING_K, 3), get(SAVED_K, 1), add(3, 5, 3), add(1, 6, 1))
        c.branch(3, 4, False, "k")
        c.add(mov(ring, 3), mov(SAVED, 1))
        c.label("k")
        c.add(put(3, RING_K), put(1, SAVED_K))
        c.add(get(RING_J, 3), add(3, 5, 3))
        c.branch(3, 4, False, "j")
        c.add(mov(ring, 3))
        c.label("j")
        c.add(put(3, RING_J))
        if not both:
            c.call(WAIT)
        # Remember the word that was copied, not one read at another time. It is also a sample.
        if both:        # copied ahead, so this can be done while the second ring is copied
            c.add(mov(BUFFERS[turn % 2] + LEVELS[0], 3), mov(BUFFERS[turn % 2] + LEVELS[1], 0))
        else:
            c.add(mov(IQ + LEVELS[0], 3), mov(IQ + LEVELS[1], 0))
        c.add(get(SAVED_J, 1), mov(4, 6),
              mov(SAVED + 4*CHUNKS, 4), load(3, 2), load(0, 5), add(1, 6, 7),
              mov(header + 16, 3), mov(header + 20, 0), store(2, 1), store(2, 3), store(5, 0))
        c.branch(7, 4, False, "s")
        c.add(mov(SAVED, 7))
        c.label("s")
        c.add(put(7, SAVED_J))
        if both:
            c.add(mov(AHEAD, 3), get(RING_J, 1), store(1, 3))
            c.call(WAIT)
            c.add(mov(BUFFERS[1 - turn % 2], 0), mov(CHUNK, 2), get(RING_J, 1), put(2, 0))
            c.call(START)       # the next chunk, while this one is worked on
            c.add(mov(RING_2 + xc_native_sum.IQ_2, 7), mov(header + 24, 2), load(7, 4), store(4, 2))
        c.add(*cells(stub.MODES))
        c.add(*(mov(address, reg) for reg, address in enumerate(pointers)))
        c.call(kernel)
        if both:
            c.call(WAIT)
        if not both or turn == GROUP - 1:
            c.add(get(TARGET, 0), mov(source, 1), mov(size, 2), put(2, 0))
            c.call(START)
        c.add(*cells(INTERRUPTS_ON))
        if both and turn < GROUP - 1:
            c.add(get(RING_J, 3), mov(ring, 4))
            c.branch(3, 4, True, "watch", 1)
            return          # the next turn's code follows
        c.add(get(TARGET, 2), mov(size, 5), add(2, 5, 2))
        if limit is None:
            c.add(mov(OUT + STREAM*(96 if both else size), 4))
            c.branch(2, 4, False, "same")
            c.add(mov(OUT, 2))
            c.label("same")
            c.add(put(2, TARGET))
            if not both:
                c.add(get(COUNT, 2), mov(LOOPS, 3), store(2, 3))
            # At the end of a lap: without pauses, nothing else looks at WATCH.
            c.add(get(RING_J, 3), mov(ring, 4))
            c.branch(3, 4, True, "watch", 1)
            c.go("poll", 1)
        else:
            c.add(put(2, TARGET), get(COUNT, 2), mov(limit, 4))
            c.branch(2, 4, False, "poll")


    start = pointers[0] - BUFFERS[0]    # where the kernel begins to read in a buffer
    for turn in range(GROUP if both else 1):
        c.turn = turn, GROUP if both else 1
        source, header = (record_at(turn), record_at(turn) + 64) if both else RECORDS[record]
        size = 96*GROUP if both else header + 32 - source
        if both:
            pointers = [start + BUFFERS[turn % 2], *pointers[1:4], source, *pointers[5:]]
            source = record_at(0)
        chunks(turn)
    c.turn = None

    c.label("leave")
    c.call(WAIT)
    if park:
        c.add(*cells(INTERRUPTS_OFF))
        start_search("not ours")
        c.label("not ours")
        c.add(*cells(INTERRUPTS_ON))
    if not both:
        c.add(mov(LOOPS, 3), get(COUNT, 2), store(2, 3))
    c.add(mov(DONE, 3), mov(1, 2), store(2, 3))
    c.add(jump(WAIT_LOOP[0]))


def record_at(turn):
    return RECORDS_AT + 96*turn


def both_pointers(first):
    """r0 to r7 for xc_native_sum.py. r0 is in the first of the two buffers."""
    if BOTH_END > 0x7C800 or not 0x2BF40 <= ROWS_2 <= 0x2C400 - 1056:
        raise ValueError("the second ring's memory is not where it was found free")
    return [IQ + first[0]] + stub.short_pointers(DATA, WORK, (0, *first[1:]))[1:7] + [RING_2 + first[7]]


def loop(address, kernel, limit, record="q14", park=False, both=False):
    """Return the loop image. limit: chunks before it ends, or None for a stream."""
    from xc_native_image import hw_image
    stub.check_code(address)
    stub.check_code(kernel)
    source, header = RECORDS[record]
    size = header + 32 - source
    if park and limit is not None:
        raise ValueError("only a stream ends when Linux is gone: use it to park")
    if limit is None:
        if STREAM*size > OUT_SIZE:
            raise ValueError("use video records for a stream")
    elif not 1 <= limit <= OUT_SIZE // size:
        raise ValueError(f"use 1 to {OUT_SIZE // size} chunks")
    if both and record != "video":
        raise ValueError("the kernel for both rings only makes video")
    code, _, first = xc_native_sum.build() if both else build(True)
    pointers = both_pointers(first) if both else stub.short_pointers(DATA, WORK, first)
    labels = {}
    for _ in range(2):
        c = Code(address, labels, both)
        write(c, kernel, pointers, limit, record, park, both)
        labels = c.labels
    c.flush()
    c.fill(8)
    if len(c.raw) % 16:
        c.raw += NOP*4
    stub.check_code(address + len(c.raw))
    check_cache((address, len(c.raw)), (kernel, len(hw_image(code))),
                (START & ~15, 144))
    return b"".join(c.raw[i:i+16][::-1] for i in range(0, len(c.raw), 16))


if __name__ == "__main__":
    number = lambda s: int(s, 0)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("hook", type=Path)
    parser.add_argument("loop", type=Path)
    parser.add_argument("--hook-address", type=number, required=True)
    parser.add_argument("--loop-address", type=number, required=True)
    parser.add_argument("--kernel", type=number, required=True)
    how = parser.add_mutually_exclusive_group(required=True)
    how.add_argument("--chunks", type=number, help="end after this many")
    how.add_argument("--stream", action="store_true", help="go on in a ring of records")
    parser.add_argument("--record", choices=RECORDS, default="q14")
    parser.add_argument("--park", action="store_true", help="stop the stock link search while HOLD is 1")
    parser.add_argument("--both", action="store_true", help="add the second ring: needs --stream and its kernel")
    args = parser.parse_args()
    raw = loop(args.loop_address, args.kernel, args.chunks,
               "video" if args.stream else args.record, args.park, args.both)
    args.hook.write_bytes(hook(args.hook_address, args.loop_address))
    args.loop.write_bytes(raw)
    print(f"{len(raw)} bytes")
