	.text
	.word 0x601a
	.long end_text-text,0,0,0,0,0
	.word 1
text:
	move.l 4(%sp),%a1
	cmpi.b #'P',0x80+126(%a1)
	bne.s normal
	move.w 0x80+120(%a1),%d2
	move.w #0x10b,-(%sp)	| Pgetpid
	trap #1
	addq.l #2,%sp
	cmp.w %d2,%d0
	beq.s normal
	move.w #1,-(%sp)
	bra.s terminate
normal:
	move.w #0x1234,-(%sp)
terminate:
	move.w #0x4c,-(%sp)
	trap #1
end_text:
