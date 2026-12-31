/* SPDX-License-Identifier: GPL-2.0-only */
/* Turns the MMU on: DJI's addresses 0x10000000 and 0xFD200000 become plain memory. Then main(). */
.syntax unified
.arch armv7ve
.fpu neon-vfpv4
.global _start
_start:
  ldr r0,=vec; mcr p15,0,r0,c12,c0,0
  ldr sp,=0x47000000
  cps #0x17; ldr sp,=0x46f00000
  cps #0x1b; ldr sp,=0x46e00000
  cps #0x13
  mrc p15,0,r0,c1,c0,2; orr r0,#0xf00000; mcr p15,0,r0,c1,c0,2; isb
  mov r0,#0x40000000; vmsr fpexc,r0
  ldr r0,=0x44000000; mov r1,#0; ldr r3,=0xc02
1: orr r2,r3,r1,lsl #20; str r2,[r0,r1,lsl #2]; add r1,#1; cmp r1,#4096; bne 1b
  mov r1,#0
2: ldr r2,=0x50000c02; add r2,r2,r1,lsl #20; add r4,r1,#0x100; str r2,[r0,r4,lsl #2]; add r1,#1; cmp r1,#64; bne 2b
  ldr r4,=0xfd2; ldr r2,=0x60000c02; str r2,[r0,r4,lsl #2]
  mcr p15,0,r0,c2,c0,0; mov r1,#0; mcr p15,0,r1,c2,c0,2; mvn r1,#0; mcr p15,0,r1,c3,c0,0
  dsb; mcr p15,0,r1,c8,c7,0; isb
  mrc p15,0,r0,c1,c0,0; orr r0,#1; bic r0,#2; mcr p15,0,r0,c1,c0,0; isb
  bl main
  mov r0,#0x18; ldr r1,=0x20026; svc 0x123456
.balign 32
vec: b .; b und; b .; b abt; b abt; b .; b .; b .
abt: sub r0,lr,#8; mrc p15,0,r1,c6,c0,0; b fault
und: sub r0,lr,#4; mov r1,#0; b fault
