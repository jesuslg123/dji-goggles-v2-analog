# SPDX-License-Identifier: GPL-2.0-only
"""Model a live IQ stream through the XC4500 #0 kernel, below the stock work.

The radio fills three 1 ms slots in a circle and pauses 3 ms every 20 ms. The
stock task takes the core whenever it wants. Our loop gets the rest: it copies
one chunk by DMA while it demodulates the previous one. A chunk is lost if the
radio overwrites it before its copy ends.

This is a time model only. It runs no DSP code and touches no hardware.
"""
import argparse
from dataclasses import dataclass
from random import Random

SLOT_CHUNKS = 120           # 122,880 bytes of IQ per 1 ms slot
SLOTS = 3
CHUNK_US = 1000 / SLOT_CHUNKS
CHUNK_IN, CHUNK_OUT = 1024, 128     # bytes: IQ, q14 video


@dataclass(frozen=True)
class Model:
    kernel_us: float = 5.9      # measured on the goggles
    stock_load: float = 0.215   # measured, tuned receive-only
    burst_us: float = 828       # longest stock stretch measured
    dma_mb_s: float = 400       # measured: 740 with DDR, 1700 from the IQ ring
    sync_us: float = 0.3        # start copies, check the queue: assumed
    period_us: float = 20000
    pause_us: float = 3000
    lag_chunks: int = 2         # stay this far behind the radio's writer
    by_slot: bool = False       # True: wait for whole slots instead

    @property
    def work_us(self):
        """One chunk: the kernel and both copies overlap, then a hand-over."""
        copies = (CHUNK_IN + CHUNK_OUT) / self.dma_mb_s
        return max(self.kernel_us, copies) + self.sync_us

    @property
    def load(self):
        """Share of the core over a whole radio period, stock work included."""
        active = 1 - self.pause_us / self.period_us
        return self.stock_load + active * self.work_us / CHUNK_US


def stock_bursts(model, end, seed):
    """Stock busy intervals: full-length bursts at the measured average load."""
    if not model.stock_load:
        return []
    rng = Random(seed)
    gap = model.burst_us * (1/model.stock_load - 1)
    out, now = [], rng.uniform(0, gap)
    while now < end:
        out.append((now, now + model.burst_us))
        now += model.burst_us + gap * rng.uniform(0.7, 1.3)
    return out


def chunks(model, end):
    """Yield (time the chunk is complete, time it may be read, deadline)."""
    active = int((model.period_us - model.pause_us) / 1000)
    start = 0.0
    while start < end:
        for slot in range(active):
            for k in range(SLOT_CHUNKS):
                begin = start + slot*1000 + k*CHUNK_US
                done = begin + CHUNK_US
                if model.by_slot:
                    ready = start + (slot + 1)*1000
                else:
                    ready = done + model.lag_chunks*CHUNK_US
                # The writer returns to this place three slots later. After a
                # pause it starts again at slot 0.
                if slot + SLOTS < active:
                    dead = begin + SLOTS*1000
                else:
                    dead = start + model.period_us + (slot % SLOTS)*1000 + k*CHUNK_US
                yield done, ready, dead
        start += model.period_us


def simulate(model, ms=1000, seed=1):
    """Run the queue. Returns lost chunks, total and the worst delay in us."""
    bursts = stock_bursts(model, ms*1000 + 50000, seed)
    at, now = 0, 0.0
    lost = total = 0
    worst = 0.0

    def advance(t, work):
        """Do `work` us from t, giving way to the stock task."""
        nonlocal at
        while at < len(bursts):
            first, last = bursts[at]
            if t + work <= first:
                break
            if t < first:
                work -= first - t
            t = max(t, last)
            at += 1
        return t + work

    copy = CHUNK_IN / model.dma_mb_s
    for done, ready, dead in chunks(model, ms*1000):
        total += 1
        begin = advance(max(now, ready), 0)
        if begin + copy > dead:
            lost += 1           # skip it: it no longer holds this chunk
            now = begin
            continue
        now = advance(begin, model.work_us)
        worst = max(worst, now - done)
    return lost, total, worst


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ms", type=int, default=2000)
    args = parser.parse_args()
    cases = [("design", Model()),
             ("wait for whole slots", Model(by_slot=True)),
             ("DMA at 200 MB/s", Model(dma_mb_s=200)),
             ("DMA at 150 MB/s", Model(dma_mb_s=150)),
             ("DMA at 123 MB/s", Model(dma_mb_s=123)),
             ("hand-over 1 us", Model(sync_us=1.0)),
             ("hand-over 1.5 us", Model(sync_us=1.5)),
             ("stock load 27 %", Model(stock_load=0.27)),
             ("previous kernel, 7.1 us", Model(kernel_us=7.1))]
    print(f"{'case':26}{'load':>7}{'lost':>9}{'worst delay':>13}")
    for name, model in cases:
        runs = [simulate(model, args.ms, seed) for seed in range(5)]
        lost = sum(r[0] for r in runs) / sum(r[1] for r in runs)
        print(f"{name:26}{model.load:7.1%}{lost:9.2%}{max(r[2] for r in runs)/1000:10.2f} ms")
