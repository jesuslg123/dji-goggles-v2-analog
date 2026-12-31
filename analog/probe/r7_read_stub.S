/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * r7_read_stub.S: hot-patch for the dead SDR_AP_CMD_SDR_DEBUG_READ handler
 * of cp_RTOSa.bin V01.07 (sha256 81b1ef3b...).
 *
 * Stock firmware dispatches cmd_id=6 to 0x10052044, an empty stub:
 *   0x10052044: e320f000  nop
 *   0x10052048: ea000cd6  b 0x100553A8   (ack-only exit)
 * Only 8 bytes are free there, so the patch is split:
 *
 *   1. Trampoline (8 bytes) written over 0x10052044..0x1005204B:
 *        0x10052044: e51ff004  ldr pc, [pc, #-4]
 *        0x10052048: <handler address>
 *      It jumps to the full handler below (placed in free R7 RWX heap,
 *      the 0x10E35AE0..0x113B5000 window).
 *
 *   2. Handler: copies one 32-bit word from any address the R7 can read
 *      into a mailbox in Non-Secure DDR and falls back to the stock
 *      ack-only exit, so the dispatcher ACK still works and the Linux
 *      sender can synchronise on it.
 *
 * Dispatcher context at entry (verified against the write handler at
 * 0x1005204C, which parses the same message):
 *   [sp, #0x6C] -> payload: [0]=cmd_id, [1..4]=u32 addr LE,
 *                 [5]=core (0 for R7), [6]=data_type (0 = u32)
 *   [sp, #0x78] -> dispatcher context
 *
 * Mailbox at 0x0BBDF000 (inside the 0x0B6DA000..0x0BBDA000 Non-Secure DDR
 * window, verified free in hardware scans):
 *   +0x00: u32 magic 0x52444233 ("RDB3")
 *   +0x04: u32 sequence (always 0; Linux syncs on the ACK instead)
 *   +0x08: u32 requested addr (echo)
 *   +0x0C: u32 value read
 * The handler cleans D-cache over the mailbox with the ROM's own
 * dcache_clean_inv_range (0x10155CE4) so /dev/fmem sees coherent data.
 */

.arm
.syntax unified

.equ RT7_FN_DCACHE_CLEAN_INV_RANGE, 0x10155CE4
.equ RDB_MAILBOX, 0x0BBDF000
.equ RDB_MAGIC, 0x52444233

/* Trampoline: exactly 8 bytes, installed at 0x10052044. */
.global r7_read_trampoline
r7_read_trampoline:
    ldr   pc, [pc, #-4]
    .word HANDLER_ADDR

/* Handler: linked at HANDLER_ADDR when the loader picks the address. */
.global r7_read_stub_handler
r7_read_stub_handler:
    /* r12 := payload pointer */
    ldr   r12, [sp, #0x6C]
    /* r0 := requested address, payload[1..4] little-endian */
    ldrb  r0, [r12, #1]
    ldrb  r1, [r12, #2]
    ldrb  r2, [r12, #3]
    ldrb  r3, [r12, #4]
    orr   r0, r0, r1, lsl #8
    orr   r0, r0, r2, lsl #16
    orr   r0, r0, r3, lsl #24
    /* r1 := *r0 (u32; data_type 0 for the mailbox protocol) */
    ldr   r1, [r0]
    /* r2 := fixed mailbox */
    ldr   r2, =RDB_MAILBOX
    /* mailbox[0] = magic, [2] = addr echo, [3] = value, [1] = 0 */
    ldr   r3, =RDB_MAGIC
    str   r3, [r2]
    str   r0, [r2, #8]
    str   r1, [r2, #12]
    mov   r3, #0
    str   r3, [r2, #4]
    /* Clean+invalidate D-cache over the 16-byte mailbox: (start, end, line) */
    ldr   r3, =RT7_FN_DCACHE_CLEAN_INV_RANGE
    add   r0, r2, #16
    mov   lr, pc
    bx    r3
    /* Return to the stock ack-only exit path of the dispatcher. */
    ldr   r0, =0x100553A8
    bx    r0
.ltorg
