/* A classic PRG, including a real relocation at 'message_ptr'. */
	.section .text
	.word 0x601a
	.long end_text - text,4,4,0,0,0
	.word 0
text:
	cmpa.l #0,%a0
	bne failed
	move.l 4(%sp),%a0
	cmpa.l #0x6f00,%a0
	bne failed
	cmp.l #0x7000,8(%a0)
	bne failed
	| An exact mapping cannot replace the basepage.
	move.l #0x6000,%d3
	bsr map_page
	cmp.l #-36,%d0
	bne failed
	| A new image starts without access to the page below the basepage.
	move.w #1,-(%sp)
	move.l #4096,-(%sp)
	move.l #0x5000,-(%sp)
	move.w #0x17d,-(%sp)
	trap #1
	lea 12(%sp),%sp
	cmp.l #-25,%d0
	bne failed
	| The explicit mixed-page selector doesn't change ordinary W+X admission.
	move.l #7,%d1
	move.l #4096,%d2
	bsr protect_text
	cmp.l #-36,%d0
	bne failed
	move.l #0x100,%d1
	move.l #8192,%d2
	bsr protect_text
	cmp.l #-25,%d0
	bne failed
	move.l 4(%sp),%a0
	move.l 16(%a0),%a1
	cmp.l #0x51525354,(%a1)
	bne failed
	bsr mixed_code
	cmp.l #0x51525355,(%a1)
	bne failed
	move.l 24(%a0),%a1
	tst.l (%a1)
	bne failed
	move.l #1,(%a1)
	lea raw_tail(%pc),%a1
	move.b #'?',126(%a1)
	clr.l -(%sp)
	move.l %a1,-(%sp)
	pea staged_path(%pc)
	clr.w -(%sp)
	move.w #0x4b,-(%sp)
	trap #1
	lea 16(%sp),%sp
	cmp.l #0x1234,%d0
	bne failed
	move.l message_ptr(%pc),-(%sp)
	bra print
failed:
	pea failure(%pc)
print:
	move.w #9,-(%sp)
	trap #1
	addq.l #6,%sp
	clr.w -(%sp)
	trap #1
map_page:
	clr.l -(%sp)
	move.l #-1,-(%sp)
	move.l #0x100022,-(%sp)
	move.l #3,-(%sp)
	move.l #4096,-(%sp)
	move.l %d3,-(%sp)
	move.w #0x17e,-(%sp)
	trap #1
	lea 26(%sp),%sp
	rts
protect_text:
	move.l %d1,-(%sp)
	move.l %d2,-(%sp)
	move.l #0x7000,-(%sp)
	move.w #0x17c,-(%sp)
	trap #1
	lea 14(%sp),%sp
	rts
| This longword crosses two independently faulted file pages.
	.space 4094-(.-text)
message_ptr:
	.long success-text
success:
	.asciz "OrthoTOS native PRG entry and relocation: PASS\r\n"
failure:
	.asciz "OrthoTOS native PRG entry and relocation: FAIL\r\n"
	.space 8192-(.-text)
staged_path: .asciz "C:\\STAGED.PRG"
	.even
raw_tail: .space 128
mixed_code:
	addq.l #1,(%a1)
	rts
end_text:
	.long 0x51525354
	.long message_ptr-text
	.byte 0
