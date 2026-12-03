	.text
	.globl _start
_start:
	move.l 4(%sp),-(%sp)
	jsr staged_test
