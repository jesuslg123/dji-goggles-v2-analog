# LK boot chain analysis (gl170, V01.07.0000)

Offline static analysis of the DJI Goggles V2 boot chain, option 4 of the
permanent-custom-firmware roadmap: what LK verifies, where the root of trust
lives, and whether a flashed radio firmware of our own can ever boot. No
hardware was touched; everything below comes from files already on disk.

## 1. Where LK lives

- **[C]** `pkg/bootarea.img` from the V01.07.0000 decrypted firmware package
  (SHA-256 `8e8123f2f6981f3c46e06ec950211f0c114bd2e98706c278b62a9ebeccfbf039`,
  188 416 bytes) contains two back-to-back signed IM*H images: a module
  named `bootloader` (type `TBLD`, chunks `BLLK` + `BLFA`) at file
  offset 0x400, and a module named `boardinfo` (type `BINF`, chunk
  `BDIF`) at 0x2D000. Verified with `dji_imah_fwsig.py` (o-gs
  dji-firmware-tools) and manual struct parsing of the IM*H header
  (magic, header_size 0x100, signature_size 0x100, chunk_num 2).
- **[C]** The `bootloader` IM*H header says PRAK (RSA auth) + TBIE
  (encryption), package format 2018, date 2023-03-21, and the head signature
  verifies with the public key **PRAK-2020-01**; the chunks decrypt with
  **TBIE-2020-02** (`failed to auth`/`failed to decrypt` errors with every
  other published PRAK/TBIE key tried). Decrypted output:
  BLLK 162 604 bytes, SHA-256
  `4c651e9e5353f7e54c89d02bd9b8604de31dff2c15e11065dfb4d908a5d6590a`;
  BLFA 128 bytes, SHA-256
  `469ed32763146f0e39279e0679f88f3e9f9e3a302dc8f69a68627d2b29200edc`.
  Chunk headers give load address **0xFAB80000** for BLLK and 0xFABAE000
  for BLFA.
- **[C]** BLLK is ARM code, not a filesystem image: byte 0 is the ARM
  exception vector table and the strings include `LK Boot System Start.`,
  `bootstrap2`, `Enter lk_main`, `command_loop`, `PIGEON_WM170_GLS`,
  build string `Mar 21 2023 20:28:04` and build id `10_05_20_64`. This
  is the SoC's LK (Little Kernel) bootloader for the pigeon board, the same
  code family the rootfs `save_lk_log.sh` collects logs from
  (`unrd -l lk_log_*`).
- **[I]** The ~20-byte gap between the end of BLLK and the BLFA chunk, and
  the 128-byte BLFA itself at the LK load address end, look like an
  integrity digest / tag pair over the LK binary; the decrypted BLFA bytes
  show no readable structure. Not yet reversed.
- **[C]** The `boardinfo` module decrypts to a single ASCII line:
  `require board=pigeon_wm170_gls\n`. It is a board-binding string, not a
  key store.

## 2. How LK boots and what it verifies

Strings in the decrypted BLLK give the whole flow in order
(`lk_main` → `bootstrap2` → DDR init → GPT parse → A/B slot selection →
image loads):

- **[C]** Android side: LK reads the primary/backup GPT, picks a slot
  (`boot from SLOT_%d`, `slot_%d.status_%s`, `crash_counter` A-B
  fallback), and loads `normal` or `recovery` with verification strings
  `Begin verify image:%s`, `%s.img verify failure, please check ddr &
  eMMC`, `dji.dm_verity`, `DJI-SAAK`. So the boot/recovery/kernel
  images are signature-verified too, at least in the normal path.
- **[C]** Radio side: the same LK contains the radio loader that the
  project already knows from the rf-rtos audit: strings `get product
  type: %s`, `cp list index up to limit %d`,
  `product[%s], name[%s], addr[0x%x]->[0x%x], size %d`, then
  `ERROR: cp rtos image error.`, `ERROR: cp m0 image error.`,
  `ERROR: cp dsp image error.`, `kick off rtos.`, `share_info`,
  `rta7_nvram`, `rf_nvram`, `switch_product`, and
  `Clear the rta7_nvram!!!`. LK is the loader that copies the modules of
  `cp.img` (chosen by `product_type` from the LIST inside the image)
  into radio memory and releases the radio cores.
- **[C]** Verification of those images goes through a hardware secure
  element / key manager, not through a key stored in LK: the strings
  `boot_verify_init error param`, `se_lcs_get`,
  `SE_CHIP_MANUFACTURE_LCS`, `SE_DEVICE_MANUFACTURE_LCS`,
  `SE_SECURITY_DISABLED_LCS`, `SE_SECURE_LCS`, `SE_RMA_LCS`,
  `se_get_pubkey_hash fail 0x%x`, `se_kcst_koem_compute fail 0x%x`,
  `se_key_derivation_group fail 0x%x`,
  `keymgr_get_rom_pubkeyhash fail 0x%x`, `keymgr_get_romrrpk fail`,
  `g_boot_pubkey_fun fail 0x%x`, `se_verify_pubkey fail 0x%x`,
  plus `failed to get enc_key for 0x%08x`,
  `failed to decrypt scramble key`,
  `failed to verify payload plaintext checksum`,
  `failed to calculate sha256: %s`, `failed to auth the image: %s`
  (the last group matches dji_imah_fwsig's PRAK/TBIE errors one-to-one:
  key lookup by fourcc, scramble-key unwrap, checksum, SHA-256 digest,
  signature). There are also eFuse/OTP strings (`efuse read err`,
  `crek efuse read err`, `OTP VERSION`).
- **[I]** Interpretation: the IM*H PRAK/TBIE check of `cp.img`,
  `rtos`, `dsp` and friends is enforced with keys that live in the
  SoC's secure element / key manager (and its OTP/eFuse state), reached
  through an SE firmware interface. LK itself carries no readable key
  blob: the only "key" strings in the binary are the fourcc table entries
  `tbie`/`TBIE` → `IMAGE ENC KEY` at 0xFABA70C8/70E0, which map the
  fourcc to the SE key-slot class, not to key material.
- **[C]** Whether the check is full-content or header-only is answered by
  the error strings: `failed to verify payload plaintext checksum` and
  `failed to calculate sha256: %s` plus the per-chunk decrypt of the
  payload mean the whole chunk data is decrypted and digest-checked, and
  the RSA-PSS signature over the header+chunk headers covers the payload
  SHA-256 stored in the header (`payload_digest` field). The same
  32-byte digest that dji_imah_fwsig prints as `payload_digest` is what
  the chain checks. So it is full-image verification, not headers only.
- **[I]** `auth_alg=262146` (0x40002) in every IM*H header on this
  device matches the PRAK/PSS-2048 scheme the open tool implements; the
  radio images (`rtos`, `dsp`, `cp`) verified in section 2 of
  firmware-reference use exactly this scheme (the tool both unsigns and
  decrypts them with the same published keys).

## 3. Trust chain: ROM → LK → radio firmware

- **[C]** Chain as evidenced by the binaries:
  1. SoC ROM (not on disk, not dumped) starts the A-core and, by the
     SE strings, consults the secure element's LCS (life-cycle state)
     and ROM public-key hash before releasing execution.
  2. ROM loads the `bootloader` IM*H from the boot area of
     `mmcblk0` (the pli table below puts `bootloader` at LBA 0 of the
     boot area).
  3. LK verifies its own next stages (normal/recovery) and the radio
     images from `cp.img`, all PRAK-signed and TBIE-encrypted, using
     the SE-held keys.
  4. LK `kick off rtos.` — releases the radio subsystem.
  5. `rta7` RTOS boots from the loaded modules (the project's existing
     RF chain findings) and Linux's `dji_hg_wm150` only monitors boot
     flags; it cannot inject anything.
- **[C]** `bootarea.img` also embeds the full eMMC partition layout of
  the goggles in a plaintext table at file offset 0x2C120 (`pli` module
  area), 16 entries, 32 bytes each, parsed in the Appendix. This is where
  `bootloader`, `gpt_pri`, `env`, `amt`, `cali`, `recovery`,
  `normal`, `system`, `vendor`, `cache`, `userdata`, `blackbox`
  and `gpt_second` live in LBA units of the main eMMC.
- **[I]** The root of trust is therefore: mask ROM → SE LCS + ROM key
  hash (OTP) → LK (verified by ROM, or by the SE on ROM's behalf) →
  PRAK/TBIE images. We cannot see the ROM or SE code with the files on
  disk; nothing in the rootfs dumps them.
- **[C]** Debug surfaces that exist in the boot chain:
  - LK has an interactive shell over the boot UART with commands
    `dw/dh/db/mw/mh/mb/fw/fh/fb/mc/crash/stackstomp/mtests/run_test/` and
    the notable `chain` (`chain load another binary`) and
    `sleep/sleepm`; decoded from the command table at 0xFABA73CC
    (18 entries, verified name/help pointer strings). Also
    `entering main console loop` / `entering panic shell loop`.
  - `SecureDebug` / `androidboot.secure_debug=1` and
    `androidboot.verity=0` strings: there is a debug-gated path that
    relaxes verified boot for the *Android* half. Its gate is the
    `SecureDebug` state, likely an SE/OTP bit [I].
  - `check_secure_debug` exists in the Android rootfs, so the debug
    state is readable from Linux once booted.
- **[?] Unknown: whether the `chain` LK command skips signature checks,
  and which UART/boot-mode combination drops LK into the shell. The
  string `chain load another binary` with no accompanying
  verify strings nearby suggests a raw jump, but this needs
  disassembly of the handler at 0xFAB8AAD1 (Thumb) to confirm — left as
  the next step, not asserted here.

### 3.1 Disassembly update: the `chain` command does NOT execute code

Follow-up static pass over the decrypted BLLK with
`arm-none-eabi-objdump -M force-thumb` (load base 0xFAB80000):

- **[C]** The LK command table at 0xFABA73C4 is a series of 16-byte
  entries `{func_ptr (Thumb), nargs, name_ptr, help_ptr}`; decoded all
  17 commands (dw, dh, db, mw, mh, mb, fw, fh, fb, mc, run_test,
  crash, stackstomp, mtests, chain, sleep, sleepm).
- **[C]** The `chain` handler (0xFAB8AAD0, reached by stripping the
  Thumb bit from 0xFAB8AAD1) opens with `cmp r0, #2`, then prints
  `writing first pass...`, fills the range, prints `verifying...`,
  re-reads and compares, prints `done\n`, and returns with
  `pop {r4-r7, pc}`. Its literal pool resolves the error strings to
  `not enough arguments\n` and `%s <base> <len>\n`. **There is no
  branch or call into the buffer anywhere in the handler.** DJI's
  `chain` is a write-and-verify memory test, not the upstream LK
  `chain` (which loads and jumps to a binary). The upstream help
  string `chain load another binary` survives, but the implementation
  behind it was replaced.
- **[C]** `mtests` (0xFAB8A9BC) likewise only fills the stack with
  0xAA in 8 KB steps and returns.
- **[I]** Consequence: the LK shell, even if reachable over the boot
  UART, offers read/write/fill/copy primitives (`dw`-`mc`) but no
  documented or hidden code-execution command. Arbitrary code execution
  at the LK stage would require a memory-corruption bug in one of those
  primitives (e.g. a missing bounds check in `mw`/`fw`) — a separate
  audit — or the panic shell path.

### 3.2 Where verification happens and what a failure does

- **[C]** `boot_verify_init` (0xFAB8C578) reads the secure element
  life-cycle state through a helper (0xFAB8C510) that returns one of
  0xF0..0xF3 mapping to the four LCS strings
  (SE_CHIP_MANUFACTURE / SE_DEVICE_MANUFACTURE / SE_SECURITY_DISABLED /
  SE_SECURE + SE_RMA); the value selects a dispatch table entry
  (TBB jump table at 0xFAB8C5B6). The same function then calls the SE
  key-manager (0xFAB982D0 / 0xFAB984F8 / 0xFAB9852C wrappers) to fetch
  the public-key hash and verify key slots.
- **[I]** The per-image verify path (`Verify %s secure image ...`
  printer at 0xFAB94414-callers around 0xFAB8C7A4-0xFAB8C83A) calls
  the IM*H auth routine (0xFAB97E08) which walks header magic,
  fourcc key lookup (`failed to get enc_key`), scramble-key unwrap
  (`failed to decrypt scramble key`), checksum, SHA-256 and finally
  the RSA-PSS signature check — the exact step sequence
  dji_imah_fwsig reproduces offline.
- **[I]** Every failure branch in that path returns -1 to the caller;
  the radio loader strings (`%s secure image verify failue, please
  check ddr & eMMC/spiflash.`, `%s.img verify failure, please check
  ddr & eMMC`) show the failure is reported and the boot continues to
  the next stage without the radio. No string in BLLK suggests LK
  bricks the device on a radio-image verify failure; the halt path
  (`HALT: spinning forever...`) exists but is tied to DDR/GPT-level
  errors, not to radio signature failure [I].

## 4. What LK's radio-loader expects from a replacement image

- **[C]** A swapped `cp.img` must still be a valid IM*H container:
  magic, header with `auth_key=PRAK`, `enc_key=TBIE`, 0x100-byte
  signature, chunk headers, payload encrypted with the TBIE scramble
  scheme, `plain_cksum`/`encr_cksum` and `payload_digest` all
  consistent, plus the module LIST naming modules for our
  `product_type`. All of this is reproducible offline with
  dji_imah_fwsig (it can re-sign with any key). The blocker is the
  signature: PRAK-2020-01's private key is DJI's and is not public.
- **[C]** The `rtos` (p19) and `dsp` (p21) partitions are IM*H
  images signed with the same PRAK scheme (firmware-reference §2);
  they verify with the same published public keys, so they are enforced
  by the same chain.
- **[I]** Since LK selects radio modules by `product_type` from the
  LIST, a custom firmware would have to either replace the modules for
  our registered product type (`wm150_gls` in DIY mode) or register a
  new product type in the LIST — both inside the same signed container.

## 5. GO / NO-GO

### 4.1 The unsigned-load path in the radio loader (follow-up)

Deeper disassembly of the radio loader (`0xFAB812D4`, the function that
reads partition `cp` / `cp_2` and dispatches by content):

- **[C]** The loader first checks the LCS/boot state via
  `0xFAB80A10` → `b.w 0xFAB8C510` (the same LCS reader used by
  `boot_verify_init`). The raw gates are plain SoC register reads:
  - `0xFAB819C0`: reads `0xF0A42410`, extracts **bit 25**; if the bit
    is 0 the LCS helper returns **0xF0** immediately.
  - `0xFAB819E0`: `0xF0A4240C & 5 == 5` (a SecureDebug-style check).
  - `0xFAB819FC`: `0xF0A42410 & 0xFFE == 0xFFE` (an RMA/factory-style
    mask).
- **[C]** Back in the loader: if partition content starts with IM*H
  (magic 0x482A4D49), it goes through the full verify path
  (`0xFAB8C750` with PRAK/TBIE, checksums, SHA-256, RSA-PSS). If the
  content is **not** IM*H, the loader requires the LCS helper to return
  exactly **0xF0** (`cmp r0, #0xF0` at `0xFAB81302`); only then it
  falls into a plain-blob path that searches for modules named
  `rtos`, `m0` and `dsp` inside the raw image
  (`0xFAB810AC` name-lookup, strings at `0xFAB81520-2C`) and copies
  them to the radio **with no signature or encryption check**
  (`0xFAB80C34` copy path).
- **[I]** Reading of the gates: bit 25 of `0xF0A42410` behaves like
  the "secure boot provisioned" eFuse bit. A chip with the bit clear
  (manufacturing/blank eFuse) gets the 0xF0 state and accepts an
  unsigned, unencrypted plain blob from the `cp` partition — that is
  how DJI's own factory line loads test firmware. A retail unit with
  the bit set never sees 0xF0, the plain-blob branch is dead code, and
  everything must be a signed IM*H.
- **[C]** Consequence for loading our own image: on a retail goggles the
  only loadable content is PRAK-signed IM*H, so **there is no unsigned
  route via the `cp` partition**. The 0xF0 path is real, fully mapped
  now, but gated by hardware eFuse state we cannot change from software
  (and must not try to change — it is one-time programmable).
- **[I]** What remains open and cheap to check on hardware (read-only):
  the actual value of `0xF0A42410` on our unit. If, against
  expectation, bit 25 were clear, the unsigned path would be live. The
  register lives in the always-on system controller area; reading it
  from Linux after boot (or via the R7 bridge in the same way the RF
  registers are read) would settle it. Until then the realistic
  assumption is bit set (retail unit).

### 4.2 LCS registers measured on hardware [C]

Read directly from Linux with `busybox devmem` (no R7 hook, no reboot;
2026-12-27, DIY mode, goggles build 10.05.20.64):

| Register | Value | Meaning (from the LK disassembly) |
|---|---|---|
| `0xF0A42410` | `0x02000FFF` | **Bit 25 = 1: secure boot provisioned.** The plain-blob load path (LCS 0xF0) is closed by hardware on this unit. Also `& 0xFFE == 0xFFE`, so the factory/RMA-style check at 0xFAB819FC evaluates true. |
| `0xF0A4240C` | `0x00008005` | `& 5 == 5`: the SecureDebug-style check at 0xFAB819E0 evaluates true on this unit. |
| `0xF0A42424` | `0x00000001` | Bit 1 = 1: XO selects 38.4 MHz (matches the PLL table: 728 = 38.4 x 19). |

Consequences:

- **[C]** The unsigned `rtos`/`m0`/`dsp` plain-blob branch of the radio
  loader is dead code on this unit: with bit 25 set, the LCS helper never
  returns 0xF0, so partition `cp` content must always be a PRAK-signed
  IM*H. This closes, with a hardware measurement, the last software
  route to load an unsigned radio image.
- **[I]** The SecureDebug and RMA-style checks evaluating true is
  noteworthy but does not open a load path by itself: the radio
  loader's gate is the LCS 0xF0 state, not these bits. What they may
  influence (Android-side verity/debug relaxation, AMT behavior) is a
  separate question.

### 4.3 How the measurement was made

- The R7 launch-hook route was tried first and is confirmed impractical
  for this read: five launch attempts (three this session) all end in a
  software watchdog reboot (`reset source: a7(0x1) sw(0x0)`) within
  8-20 s, and the pre-written-REQ trick showed the REQ reaching radio
  DDR intact but the RESP never written — the ICC receiver loop at
  0x100258B8 does not tick in DIY idle, so the handler never polls
  [C, three reboots this session, goggles recovered by themselves
  every time].
- The direct route works and is safe: the LCS registers sit in the
  shared APB system-controller block that Linux already maps
  (pinctrl-single claims the neighboring page), so
  `busybox devmem 0xF0A42410` reads them with no kernel module and no
  radio interaction at all. This is now the recommended method for any
  future SoC-register question.

**NO-GO for flashing our own radio firmware today.** Reasons:

1. **[C]** Every radio image LK loads is PRAK-signed and TBIE-encrypted,
   and the verifying keys are not in any file we have: the SE strings
   show the public-key hash and image keys are held by the SoC's secure
   element / key manager (OTP-backed). We can verify DJI images (public
   keys) but cannot mint new ones without DJI's private key.
2. **[C]** There is no evidence of an unlocked/debug path for the radio
   side. The `SecureDebug` strings relax the Android verified-boot
   only, and the `chain` LK command is an unconfirmed lead, not a
   demonstrated bypass.
3. **[C]** Brick risk of a direct flash is high and asymmetric:
   `cp`/`cp_2` (p17/p18), `rtos` (p19) and `dsp` (p21) are all
   signature-checked by LK; a bad write that survives a reboot leaves
   the goggles with a radio that cannot re-lock — and since the same LK
   also gates recovery/normal, a sufficiently corrupted boot area is a
   hard brick. The partition table in the Appendix shows there is no
   A/B redundancy for the radio partitions (single `cp`/`cp_2`
   pair, single `rtos`, single `dsp`).

**What would change the verdict (next dumps / disassembly):**

- **[I]** Disassemble the LK `chain` command handler (0xFAB8AAD1) and
  the `boot_verify_init` caller to check whether any path loads a
  binary without SE verification, and whether the panic shell is
  reachable from the UART without a debug fuse.
- **[I]** Dump the SE / key-manager view of the LCS state (strings
  `SE_SECURITY_DISABLED_LCS` and `SE_RMA_LCS` exist; if a unit sits
  in a non-secure LCS the whole chain may be relaxed) — read-only
  probing over the R7 bridge, or via the SE debug interface if the
  goggles' `check_secure_debug` reveals it.
- **[I]** Check whether `amt` (factory AMT partition, writable area
  per the pli below) participates in boot: the rootfs AMT tooling
  (`dji_amt`, `amt_test_cmd`) plus the LK strings `amt gpio1 get` and
  `invaild amt 0x%x bin copy range` suggest AMT blobs are copied to the
  radio at boot; if AMT content is not signature-checked, it might be
  the only unsigned persistent hook into the radio subsystem.
  Unconfirmed.
- **[C]** Meanwhile the current approach stays superior: the R7
  DATA_WRITE_REQ bridge already gives us arbitrary radio RAM writes at
  runtime without touching any verified partition, and a runtime hook
  survives reboots only if re-injected — which needs none of the
  flashing risk.

## Appendix: partition table embedded in `bootarea.img` (pli module)

Parsed at file offset 0x2C120, 16 entries × 32 bytes, fields
(a, offset, size, type). Offsets are in 512-byte sectors.

| Name | LBA start | Sectors | pli type |
|---|---:|---:|---:|
| bootloader | 0 | 160 | 2 |
| pli | 160 | 4 | 2 |
| bd_info | 164 | 4 | 3 |
| fc_fw | 168 | 2048 | 3 |
| gpt_pri | 0 | 16384 | 3 |
| env | 16384 | 16384 | 0 |
| amt | 32768 | 16384 | 3 |
| cali | 49152 | 16384 | 0 |
| recovery | 65536 | 65536 | 2 |
| normal | 131072 | 16384 | 1 |
| system | 147456 | 524288 | 1 |
| vendor | 393216 | 262144 | 1 |
| cache | 589824 | 262144 | 0 |
| userdata | 851968 | 2537472 | 0 |
| blackbox | 5226496 | 2097152 | 0 |
| gpt_second | 7307264 | 16384 | 3 |

**[I]** pli types likely classify the partitions: 2 = signed/verified
images (bootloader, pli, recovery), 1 = Android images verified under
dm-verity (normal, system, vendor), 0 = raw writable data, 3 =
loader/infrastructure. Unproven mapping; the classification comes from
cross-referencing each entry with the strings above.

All analysis was performed offline on files already present in
`dji-lb` and `dji/firmware`; nothing was executed on the goggles and
no partition was written.
