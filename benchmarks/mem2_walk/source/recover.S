// DSI/ISI/MCHK/ALIGN recover stub for the read-only MEM2 high-window walker.
// libogc2 enters this handler after saving SRR0/SRR1/CR in __ppc_excpt_buf
// and original r11/r12 in SPRG0/SPRG1. When g_probe_armed is set, skip the
// faulting instruction and return. Otherwise chain to the default handler.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT

#include <ogc/machine/asm.h>

	.extern g_probe_armed
	.extern g_probe_fault
	.extern g_probe_fault_addr
	.extern g_probe_fault_exid
	.extern PPCExcptDefaultHandler
	.extern __ppc_excpt_buf

	.section .text
	.globl mem2_fault_stub
mem2_fault_stub:
	stwu 1, -48(1)
	stw 0, 8(1)
	stw 3, 12(1)
	stw 4, 16(1)
	stw 5, 20(1)
	mfcr 0
	stw 0, 24(1)

	lis 3, g_probe_armed@ha
	lwz 4, g_probe_armed@l(3)
	cmpwi 4, 0
	beq unarmed

	mfspr 4, 19
	lis 3, g_probe_fault_addr@ha
	stw 4, g_probe_fault_addr@l(3)
	li 4, 1
	lis 3, g_probe_fault@ha
	stw 4, g_probe_fault@l(3)

	lis 5, __ppc_excpt_buf@ha
	addi 5, 5, __ppc_excpt_buf@l
	lwz 4, 0(5)
	addi 4, 4, 4
	mtspr 26, 4
	lwz 4, 4(5)
	mtspr 27, 4
	lwz 4, 8(5)
	mtcr 4
	mfspr 11, 272
	mfspr 12, 273

	lwz 5, 20(1)
	lwz 4, 16(1)
	lwz 3, 12(1)
	lwz 0, 8(1)
	addi 1, 1, 48
	rfi

unarmed:
	lwz 0, 24(1)
	mtcr 0
	lwz 5, 20(1)
	lwz 4, 16(1)
	lwz 3, 12(1)
	lwz 0, 8(1)
	addi 1, 1, 48
	b PPCExcptDefaultHandler
