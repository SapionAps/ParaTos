	.text
	.even
	.globl orthotos_enter
	.type orthotos_enter,@function
orthotos_enter:
	move.l 4(%sp),%a0	| basepage
	move.l 4(%a0),%sp	| high TPA
	move.l %a0,-(%sp)	| basepage at 4(sp) on entry
	clr.l -(%sp)		| initial return slot
	move.l 8(%a0),-(%sp)	| consumed by rts below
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
	.section .note.GNU-stack,"",@progbits
