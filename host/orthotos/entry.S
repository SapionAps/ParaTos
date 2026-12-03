	.text
	.even
	.globl orthotos_enter
	.type orthotos_enter,@function
orthotos_enter:
	move.l 4(%sp),%a0	| basepage
	move.l 8(%sp),%a1	| entry selected by GO
	move.l 12(%sp),%sp	| captured high TPA
	lea -32(%sp),%sp
	move.l %a0,-(%sp)	| basepage at 4(sp) on entry
	clr.l -(%sp)		| initial return slot
	move.l %a1,-(%sp)	| consumed by rts below
	moveq #0,%d0
	moveq #0,%d1
	moveq #0,%d2
	moveq #0,%d3
	moveq #0,%d4
	moveq #0,%d5
	moveq #0,%d6
	moveq #0,%d7
	sub.l %a0,%a0		| normal application startup
	sub.l %a1,%a1
	sub.l %a2,%a2
	sub.l %a3,%a3
	sub.l %a4,%a4
	sub.l %a5,%a5
	sub.l %a6,%a6
	move.w #0,%ccr
	rts
	.size orthotos_enter,.-orthotos_enter
	| The process-local handler identifies its own basepage even after the
	| guest changes stacks or shares an address space with its parent.
	.globl ortho_stub,ortho_stub_end
ortho_stub:
	move.l %a0,-(%sp)
	lea (0xf00- (. - ortho_stub) - 2)(%pc),%a0
	jmp ortho_trap.l
ortho_stub_end:
ortho_trap:
	cmpi.w #0x4b,8(%sp)
	bne.s .Lunknown
	movem.l %d1-%d2/%a1-%a2,-(%sp)
	lea 26(%sp),%a1		| packed mode and three long arguments
	move.l %a1,-(%sp)
	move.l %a0,-(%sp)
	jsr ortho_pexec
	addq.l #8,%sp
	movem.l (%sp)+,%d1-%d2/%a1-%a2
	bra.s .Lreturn
.Lunknown:
	moveq #-32,%d0
.Lreturn:
	move.l (%sp)+,%a0
	rts
	.section .note.GNU-stack,"",@progbits
