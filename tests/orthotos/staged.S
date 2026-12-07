	.text
	.globl _start
_start:
	move.l %a0,-(%sp)
	move.l 8(%sp),-(%sp)
	jsr staged_test
