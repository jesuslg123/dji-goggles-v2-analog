# DSP core reset map: LK hand-off and R7 syscon (offline, 2026-12-27)

Step 1 of the XC4500 plan: find the per-core reset so we can stop the
sleeping DSP, write our code, and release it. Static analysis of BLLK
(LK bootloader) and cp_RTOSa.bin V01.07 only; no hardware was touched.

## The LK radio hand-off

Boot descriptor table at BLLK 0xFABA7108 (7 entries, 16 bytes each:
name, load_addr, kick_func):

| Partition | Load addr | Kick function |
| --- | --- | --- |
| rf_nvram | 0x17000000 | 0xFAB811FD |
| cp | 0x09000000 | 0xFAB811B1 |
| amt | 0x17000000 | 0xFAB80DB9 |
| rta7_nvram | 0x17000000 | 0xFAB80DB9 |

The cp kick (0xFAB811B1) calls 0xFAB807BC, which builds the share-info
hand-off: a 1160-byte struct tagged with magic 0x43494E54, product
index from 0xFAB804CC, then iterates a per-product table calling
0xFAB80600. This is the block the R7 reads at boot to know which
modules to load. [C: instructions; I: struct role]

The final table entry only prints the kick message (wrapper at
0xFAB81230); the real releases happen per-partition via the kick
functions above. BLLK contains no DSP-core release register writes.
[C] The runtime DSP control therefore lives in the R7. [I]

## The R7 syscon map

The R7 maps 0xFD000000..0xFD100000 (MMU flags 0x00020033). Sequences
found in cp_RTOSa.bin:

| Site | Sequence |
| --- | --- |
| 0x1008B7BC (DUSS service) | [0xFD000024]=0, [0xFD0020E0]=0, [0xFD002004]=1 |
| 0x100B0740 (disp service) | [0xFD000018]=0xE00, [0xFD00001C]=0xE00, [0xFD000024] bit0 or 1, [0xFD004000]=1 |
| 0x100ADF20 | [0xFD000018]=0x80, [0xFD00001C]=0x80, [0xFD000024]=3, [0xFD007000]=3 |
| 0x100AC378 | [0xFD000024]=3, [0xFD000018]=[0xFD00001C]=0x118 |

Working map [I]: 0xFD000018 and 0xFD00001C are clock-gate masks per
subsystem (written in pairs then a 100-tick delay), 0xFD000024 is a
block select or mask, and per-block control pages live at 0xFD002000,
0xFD004000 and 0xFD007000 with +4 as the run or halt bit (write 1
releases) and +0xE0 as status or clear. Which page belongs to which
DSP is NOT yet established [?].

## How to settle the mapping (next session, read-only)

1. From Linux, busybox devmem can read 0xFD000000-area registers
   (the syscon is APB; the LK agent already read 0xF0A42410 this way
   with no radio interaction). Read 0xFD000018, 0xFD00001C,
   0xFD000024 and the three +0xE0 status words while the radio is
   idle.
2. Correlate with the known DSP state: XC4500 #1 sleeps with a 1 kHz
   counter in DTCM; X1643 runs the AGC. A status bit that toggles at
   1 kHz in one page identifies the XC4500 #1 block.
3. Only then: halt via the page +4 bit (write 0), verify the 1 kHz
   counter freezes, write our code, release (write 1).

## Hardware access map, measured read-only 2026-12-27

Probed live with busybox devmem and the fmem page reader. The goggles
stayed up the whole session; no reboots.

- 0xF0A42410 reads 0x02000FFF: secure boot provisioned, bit 25 set.
  Matches the LK analysis. [C]
- 0xFD000024 reads 0x00000003: two blocks active, AP-readable. [C]
- 0xFD000018 and 0xFD00001C segfault: R7-only mapping. [C]
- 0xFD002004 and 0xFD0020E0 read 0. 0xFD002000 holds ASCII data,
  not a control page from the AP view. [C]
- 0xFD004004 reads 0x00022918 and 0xFD007004 reads 0x0004001C:
  live config data. [C]
- 0xF9000000, the XC4500 number 1 DTCM, gives a short read via the
  fmem lseek path with NO reboot: the driver refuses. The earlier dd
  crash was bad skip math hitting another region. [C]
- 0xF0A42104, 0xF0A42118 and 0xF0A421B0 read 0x21E, 0x207C500C and
  0xFFFFFFFF: live clock config. 0xF0A42124 onward segfaults. [C]

Consequence: the DSP reset registers are not directly reachable from
Linux, but the proven DATA_WRITE_REQ channel lets the R7 write its own
syscon. The halt and release sequence must go through the R7 bridge,
same as every working write so far. [I]

## Session addendum (same day, follow-up probing) [C]

- The AP and the R7 see different things at the same 0xFD00xxxx
  addresses: the AP view of 0xFD002000 holds ASCII data while the R7
  firmware treats it as a control page. All syscon writes must go
  through the R7 bridge; direct AP writes would hit the wrong memory.
- The sleeping XC4500 number 1 touches nothing in shared DDR: six
  pages sampled twice four seconds apart are byte-identical. The
  halt cannot be verified by watching DDR freeze; the only live signal
  is the DTCM counter, which the AP cannot read.
- Therefore the halt and release sequence can only be verified by its
  result: after halt, stub load, dispatch-table hook and release, the
  stub mailbox answering is the pass signal; a reboot means the wrong
  block was halted. This makes the block-mapping question more
  important, not less: first mapping attempt should use the DUSS
  sequence (0xFD002004) since the disp sequence is confirmed to gate
  the display block (0xFD004000), and halting the display is known
  to reboot.

## Bring-up attempt 1 (2026-12-27, reboot 7 of the project) [C]

- The halt write to 0xFD002004 was ACKed and harmless: display and
  radio kept running. Syscon writes through the R7 bridge are safe.
- Three stub words reached 0x11E04000 with ACK before the connection
  dropped: the R7-to-DSP-DDR write channel works.
- The DUSS candidate is NOT the XC4500 number 1 halt: the DSP kept
  executing and died on the half-written code, taking the system down.
- Second bug found in the same attempt: the manual writes used the
  logical word order, but DSP program memory is group-reversed; the
  xc_copy_stub.bin output (reversed bytes) is the correct payload.
- Remaining halt candidates: 0xFD007004 (the 0x100ADF20 sequence
  block) and other bits of 0xFD000024. Both must be tested with the
  halt write first and a 1 kHz liveness check before any code load.

## Safety rule

No blind writes to 0xFD00xxxx until the read-only mapping pass is done:
these registers gate clocks for live subsystems and a wrong block halt
(for example the display path) reboots the goggles. The 6th session
reboot [C] came from a blind write to DSP data; same class of mistake.
