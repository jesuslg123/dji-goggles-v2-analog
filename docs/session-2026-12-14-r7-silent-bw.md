# Session 2026-12-14: why silent tuning is stuck at 20 MHz

Static analysis of `cp_RTOSa.bin` only (V01.07, SHA-256 `81b1ef3bc182b098…`, see
[firmware-reference.md](firmware-reference.md)). **Nothing was run on the goggles** for this note.

Tags: **[C]** confirmed (binary or hardware), **[I]** inferred, **[S]** assumed, **[?]** unknown.
Addresses are R7 VMAs, from
`arm-none-eabi-objdump -D -b binary -m arm --adjust-vma=0x10020000 cp_RTOSa.bin`.

## Question

With `analog_tune` (`SET_VT_CONFIG_INFO`: MODE=0, `SILENT_IND=1`, FREQ=`nf`) the RF registers
always read `rate 30720 kHz, bw 4` (20 MHz), whatever tag 4 (BANDWIDTH) says. Measured on
hardware with `--bw 0..3` on 2026-12-08 **[C]** ([analog-status.md](analog-status.md)). Why?

## Short answer

The R7 **hard-codes the bandwidth to `4` (20 MHz)** in the silent tuning order it sends to L1.
L1 does not "keep" the search bandwidth, as was inferred on 2026-12-08.

## Call chain (goggles, `ctx[1] != 0`)

| Step | Address | What it does | Certainty |
|---|---|---|---|
| TLV parser, goggles branch | `0x100517e4` | Tests `ctx[1]`; only the air-unit branch (`0x100519c4`) applies tag 4 | [C] |
| Tuning condition | `0x100518d0–0x10051908` | If a frequency is present, `global(0x10C6E398)+17 == 1`, SILENT_IND `== 1` and `nf` changed: `ctx+0x7c = nf`, call `0x1004CDA8` | [C] |
| Same `nf`, silence state changes | `0x10051910–0x10051934` | Compares `ctx+0x3037c2` with `global+17`; if they differ, calls `0x1004CDA8` | [C] |
| `0x1004CDA8` | `0x1004cda8–0x1004ce30` | Stores the silence state, then calls `0x10041290` (stop search), `0x10043600(ctx, flag)` and `0x1004cd4c` | [C] |
| **`0x10043600`** | `0x10043600–0x100436b4` | Builds a 28-byte **type 81** message: `+24` u8 = silence flag, **`+25` u8 = `4`** (constant, set at `0x10043674`), `+26` u16 = `nf`; sends it with `0x1005c114` | [C] |
| `0x1004cd4c` | `0x1004cd4c–0x1004cda4` | Clears `+0x334`, sets `+0xd8 = -1`, calls `0x100356e0(…, 16)`, apparently a timer; sends no frequency | [C] instructions / [I] timer |

The normal search order (`0x10038950`, type 10) carries a bandwidth index at `+26` that must be
3, 4 or 5 (10/20/40 MHz) **[C]**. The `4` in type 81 very likely uses the same coding: **20 MHz**
**[I]**, which matches the `bw 4` measured on hardware **[C]**.

## What this corrects

- [radio-rx-chain.md](radio-rx-chain.md) §6.5 attributed tuning to `0x10050c80` → `0x10041114`
  (type 9). That is wrong: `0x10050c80` is reached through another parser branch and logs
  `"Start Rob inform: freq[%d] left[%d]"` **[C]**. Which tags lead there, and what "Rob inform"
  is, is **[?]**.
- [session-2026-12-08-findings-and-architecture.md](session-2026-12-08-findings-and-architecture.md)
  §2.2 said `0x1004CD4C` sends the new frequency. The frequency travels in the message built by
  `0x10043600`.

## Consequences

- **[C]** No TLV tag changes the bandwidth of a silent tune on the goggles.
- **[S]** Patching the constant in R7 RAM to index 3 would ask for 10 MHz (15.36 Msps).
  **Not tried, and not recommended without a plan**: it is unknown whether a write reaches the
  code being executed (instruction cache), whether L1 accepts 10 MHz in silent mode, and whether
  writing R7 code is safe. Writing DSP code was followed by a reboot.
- The radio does reach 15.36 Msps through a different command, the channel scan. See
  [neonlightzz-comparison.md](neonlightzz-comparison.md).

## Not done

- No hardware test.
- How L1 (CEVA X1643 code) handles the type 81 message has not been read.
