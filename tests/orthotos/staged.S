	.text
	.globl _start
_start:
	move.l %a0,-(%sp)
	move.l 8(%sp),-(%sp)
	jsr staged_test

	.globl staged_trap_span
staged_trap_span:
	| Supexec places its return gate at the top of the virtual guest stack.
	| Use the last readable word for a complete Sversion and an incomplete
	| Bconstat, then restore the gate before returning.
	move.l (%sp),%a2
	addq.l #2,%sp
	move.w #0x30,(%sp)
	trap #1
	tst.l %d0
	ble.s .Lspan_invalid
	move.w #1,(%sp)
	trap #13
	cmpi.l #-40,%d0
	bne.s .Lspan_invalid
	moveq #1,%d0
	bra.s .Lspan_return
.Lspan_invalid:
	moveq #0,%d0
.Lspan_return:
	subq.l #2,%sp
	move.l %a2,(%sp)
	rts
