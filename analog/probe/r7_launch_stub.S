/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * r7_launch_stub.S: RTA7 read/launch hook for cp_RTOSa.bin V01.07.
 *
 * Patched into the ICC receiver poll loop (0x100258B8, 2 words -> trampoline;
 * the loop at 0x10025838 polls its channel every 1 ms via ose_delay(1)).
 * Runs once per 1 ms tick — exactly our FM slot rate. This loop was chosen
 * over the DUML reader task after 4 reboot sessions [C, 2026-12-27]: the
 * DUML task carries the dji_hg control channel; disturbing it trips the
 * heartbeat watchdog (reset source: a7 sw, ~8-20 s after launch). This
 * loop is an active poller: ose_delay is a plain sleep with the same sp
 * at the call site every iteration, like the 73 other delay(1) loops in
 * the firmware, and it is not on the watchdog chain.
 *
 *   1. Poll a request mailbox in Non-Secure DDR (Linux reads it via fmem):
 *        +0x00 cmd  (1 = read u32, 0 = idle)
 *        +0x04 addr (R7 address to read)
 *      If cmd == 1: copy *addr to the response mailbox and clear cmd.
 *   2. Optionally call a worker poll step (function pointer word, 0 = skip).
 *   3. Perform the original blocking wait and return into the poll loop.
 *
 * Register safety [C, reboot lesson 2026-12-27]: this handler runs inside a
 * live OSE task. It must preserve EVERY register the task and the ROM
 * helpers consider callee-saved, so save r0-r12 + lr explicitly (the AAPCS
 * r4-r11 are the ones that bit us), and never touch the task stack pointer.
 * The dcache_clean_inv_range call is made only after the mailbox writes,
 * with our own full frame in place, and its register usage is covered by
 * the same push.
 *
 * Mailboxes (free Non-Secure DDR, verified window 0x0B6DA000..0x0BBDA000):
 *   REQ  0x0BBDF000: cmd u32, addr u32
 *   RESP 0x0BBDF010: magic 0x52444233, addr echo u32, value u32
 * Literals are patched by the loader at install time.
 */

.arm
.syntax unified

.equ RT7_FN_OSE_DELAY, 0x10178260
.equ RT7_FN_DCACHE_CLEAN_INV_RANGE, 0x10155CE4
.equ RLS_REQ,  0x0BBDF000
.equ RLS_RESP, 0x0BBDF010
.equ RLS_MAGIC, 0x52444233

.global r7_launch_trampoline
r7_launch_trampoline:
    ldr   pc, [pc, #-4]
    .word LAUNCH_ADDR

.global r7_launch_handler
r7_launch_handler:
    /* Full frame: r0-r12, lr. The task expects ALL of these intact. */
    push  {r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, lr}

    /* r0 = REQ mailbox (literal). */
    ldr   r0, =RLS_REQ
    ldr   r1, [r0]
    cmp   r1, #0
    beq   r7_launch_no_req

    /* addr = REQ+4; value = *(u32*)addr */
    ldr   r1, [r0, #4]
    ldr   r2, [r1]

    /* RESP: magic, addr echo, value */
    ldr   r3, =RLS_RESP
    ldr   r12, =RLS_MAGIC
    str   r12, [r3]
    str   r1, [r3, #4]
    str   r2, [r3, #8]

    /* Clear cmd (ack). */
    mov   r12, #0
    str   r12, [r0]

    /* The mailbox window is Non-Cacheable Non-Secure DDR [C target_config.h],
 * so no D-cache maintenance is needed. The ROM helper call was removed:
 * fewer moving parts inside the live task (reboot lesson 2026-12-27). */

r7_launch_no_req:
    /* Optional worker poll step (pointer literal -> word, 0 = skip). */
    ldr   r0, =RLS_WORKER
    ldr   r0, [r0]
    cmp   r0, #0
    beq   r7_launch_skip
    blx   r0

r7_launch_skip:
    /* Original sequence: mov r0,#1; bl ose_delay. The blx clobbers lr;
     * the original lr is safe in our frame and restored below. */
    mov   r0, #1
    ldr   r3, =RT7_FN_OSE_DELAY
    blx   r3

    pop   {r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, lr}
    /* Back into the poll loop right after the patched delay call. */
    ldr   r0, =0x100258C0
    bx    r0

.ltorg

.align 2
r7_launch_worker_word:
    .word 0
