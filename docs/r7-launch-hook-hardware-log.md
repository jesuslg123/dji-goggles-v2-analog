# R7 launch hook: hardware sessions log (2026-12-27)

Five launch attempts, five reboots. All RAM-only: the goggles recovered by
themselves every time; nothing persistent was touched.

## Proven working [C, hardware]

- Arbitrary write into R7 memory (DATA_WRITE_REQ, cmd 09:27 via dji_mb_ctrl).
  Re-confirmed every session: 40+ words per launch, zero write failures.
- The write primitive reaches the R7 code region. Handler and trampoline
  installed at 0x10E40000 and the loop heads, no protection faults.
- Our handler executes on the R7 at least once before each reboot.
- The reboot is a software decision: dmesg shows reset source a7(0x1) sw(0x0).

## Proven broken [C, hardware]

| Session | Hook point | Primitive | Survival | Notes |
| --- | --- | --- | --- | --- |
| 1 | cmd_id=6 stub | dispatcher | n/a | mailbox never written; cmd_id=6 unreachable from host |
| 2 | raw -s 03 -c 06 | none | instant | reboots goggles; raw DUML cmd_set routing forbidden |
| 3 | DUML reader 0x1002AA10 | ose_receive_wait | ~8 s | handler ran; reboot during mailbox poll |
| 4 | DUML reader 0x1002AA10 | ose_receive_wait | ~10 s | hardened frame r0-r12+lr; same outcome |
| 5 | ICC receiver 0x100258B8 | ose_delay | ~10 s | different task and primitive; same outcome |

## Diagnosis

Sessions 3-5 share one pattern independent of hook point: our handler runs
inside a live OSE task, survives the first seconds, and the system resets.
Both blocking primitives end in the scheduler yield at 0x1017BC10 [C].

Working hypothesis [I]: the yield saves and restores task context relative to
the stack pointer at the call site. Our 56-byte frame changes what the
scheduler sees. Early context switches survive; eventually the displaced
state collides with adjacent task memory and a fatal path trips. The
observed window (8-20 s) and the SW reset source are consistent with a
heartbeat loss followed by the Android watchdog ordering the reset.

Also recorded [C]: /dev/fmem is read-only in practice. write() returns EINVAL
even as root. Mailbox writes from Linux must go through DATA_WRITE_REQ.

## Remaining options, in increasing cost

1. Stack-switch handler: enter on a private stack, work, switch back, then
   perform the original blocking call with the task sp untouched. Requires
   decoding the yield save/restore convention (disassembly already dumped).
2. Interrupt-context hook: run from an IRQ; interrupt frames are always
   fresh so nothing is displaced. Needs the IRQ vector table.
3. Keep the R7 as a data path only: writes work. Processing stays on Linux
   (the kmod pipeline works today) or moves to the XC4500 (see
   xc4500-hook-surface.md for its scheduler-invoked callback).

## Artifacts

- Reset source: dmesg line [0.207937] reset source: a7(0x1) sw(0x0).
- Loader: analog/probe/r7_read_patch.c (--launch, --unlaunch, --read).
- Handler: analog/probe/r7_launch_stub.S (32 words plus literals).
