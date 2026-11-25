/* SPDX-License-Identifier: GPL-2.0-only */

	.section .rodata, "a"
	.arm
	.align 2
	.global ums9117_ca7_resume_start
	.global ums9117_ca7_resume_data
	.global ums9117_ca7_resume_end

ums9117_ca7_resume_start:
	adr	r0, ums9117_ca7_resume_data
	ldr	r1, [r0]
	mov	ip, #0x00400000

	/* The ARM resume entry reads saved CPU state from DDR. */
1:	ldr	r2, [r1]
	tst	r2, #1
	bne	3f
	subs	ip, ip, #1
	bne	1b
2:	wfi
	b	2b

3:	dsb	sy
	ldr	r1, [r0, #4]
	bx	r1

ums9117_ca7_resume_data:
	.word	0, 0			@ PUB access ready register, ARM resume entry
ums9117_ca7_resume_end:
