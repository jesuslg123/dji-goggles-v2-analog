# STATUS (2026-12-27, hardware): NOT WORKING YET.

Five live attempts, five reboots (see r7-launch-hook-hardware-log.md). The
handler runs but the task-context displacement trips a fatal path within
8-20 s on every hook point tried. The design below is the offline analysis;
the live results are in the hardware log. Remaining options: stack-switch
handler, interrupt-context hook, or keeping the R7 as data path only.

# RTA7 launch hook: riding the DUML reader task (offline analysis, 2026-12-27)

Companion to the read stub (`r7_read_patch`): how our code gets *called* on
the R7, not just written into it. Everything here is decoded from
`cp_RTOSa.bin` V01.07 (sha256 81b1ef3b...); no hardware was touched.

## Why the DUML reader task

Three requirements drove the choice: it must run forever (no one-shot), be
woken frequently enough for 1 ms-slot work, and patching it must not disturb
its own function (our read stub rides this very task).

The task is the `0xFEEDFACE` reader at `0x1002AA10`:

```text
loop:
  0x1002AA10: mov r0, #1
  0x1002AA14: bl   0x1017AF78      ; ose_receive_wait(1): block on OSE signals
  0x1002AA18: b    0x1002ABB8     ; -> poll ICC channel 26 (DUML)
  ...          poll 0x100B5D58(26, ...), parse 0xFEEDFACE frames, dispatch
```

Wake-up path [C, instructions]: each ICC message arrival calls
`0x100B5600 -> 0x100B6340`, which sets the task's signal bit and releases
the wait. So the task wakes on every DUML message — including the ones Linux
sends continuously (`analog_tune` heartbeats, or our own read requests).

## The patch

Two words at the loop head (`0x1002AA10`) become a trampoline:

```text
0x1002AA10: ldr pc, [pc, #-4]
0x1002AA14: .word launch_handler
```

The launch handler (16 words + literals, `probe/r7_launch_stub.S`) runs one
cooperative poll step of our worker via a function pointer (patched at
install time), then performs the *original* `ose_receive_wait(1)` and jumps
back into the poll loop. Task semantics are preserved: it still blocks,
still wakes per message, still processes every DUML frame — our step just
happens before each wait.

Revert restores the two original words (`mov r0,#1; bl 0x1017AF78`).

## Cadence consideration

[?] Wake frequency follows DUML traffic, not a clock. For Phase 1 FM this
needs either periodic DUML traffic from Linux (a 1 ms heartbeat request is
enough, and doubles as a keep-alive), or a one-line change of the stub to
loop on `CNTPCT` deltas itself. The handler is position-independent so either
variant is a loader change, not a redesign.

## Tooling

```sh
make -C analog r7-launch-stub    # assemble + generate words + dry-run install/revert
./build/r7_read_patch --launch --worker <hex>   # live install
./build/r7_read_patch --unlaunch                # live revert
```

The `--worker` argument is the address of our poll-step function inside the
RWX heap; the whole `rta7` bundle (`make video-ring-test` cross-build)
lands there word-by-word with the same `DATA_WRITE_REQ` path as the read stub.
