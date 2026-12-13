#include "keytbl.h"
#include "virtual_entry.h"

	.text
	.even
	.globl orthotos_enter
	.type orthotos_enter,@function
orthotos_enter:
	move.l 4(%sp),%a0	| basepage
	move.l 8(%sp),%a1	| entry selected by GO
	move.l 16(%sp),%d0	| nonzero for accessory startup
	move.l 12(%sp),%sp	| captured high TPA
	lea -32(%sp),%sp
	move.l %a0,-(%sp)	| basepage at 4(sp) on entry
	clr.l -(%sp)		| initial return slot
	move.l %a1,-(%sp)	| consumed by rts below
	tst.l %d0
	bne.s .Laccessory
	sub.l %a0,%a0		| normal application startup
.Laccessory:
	moveq #0,%d0
	moveq #0,%d1
	moveq #0,%d2
	moveq #0,%d3
	moveq #0,%d4
	moveq #0,%d5
	moveq #0,%d6
	moveq #0,%d7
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
	.globl ortho_linea_stub
ortho_linea_stub:
	move.w %ccr,-(%sp)
	movem.l %d0-%d2/%a0-%a2,-(%sp)
	lea (0xf00- (. - ortho_stub) - 2)(%pc),%a0
	jmp ortho_linea_trap.l
	.globl ortho_gem_stub
ortho_gem_stub:
	move.w %ccr,-(%sp)
	movem.l %d1-%d2/%a0-%a2,-(%sp)
	lea (0xf00- (. - ortho_stub) - 2)(%pc),%a0
	jmp ortho_gem_trap.l
	.globl ortho_virtual_stub
ortho_virtual_stub:
	move.w %ccr,-(%sp)
	movem.l %d0-%d7/%a0-%a6,-(%sp)
	lea (0xf00- (. - ortho_stub) - 2)(%pc),%a0
	jmp ortho_virtual_trap.l
ortho_stub_end:
	.if (ortho_stub_end-ortho_stub)>ORTHO_STUB_BYTES
	.error "PRG trap entries overlap the per-image metadata"
	.endif
ortho_trap:
	movem.l %d1-%d2/%a1-%a2,-(%sp)
	lea 24(%sp),%a1		| WORD opcode followed by packed arguments
	move.l %a1,-(%sp)
	move.l %a0,-(%sp)
	jsr ortho_gemdos
	addq.l #8,%sp
	movem.l (%sp)+,%d1-%d2/%a1-%a2
	move.l (%sp)+,%a0
	rts
	| Register-based TRAP #2; the synthetic return PC is already on USP.
	.type ortho_gem_trap,@function
ortho_gem_trap:
	move.l %a0,-(%sp)	| image basepage supplied by the bound stub
	move.l %d1,-(%sp)
	move.l %d0,-(%sp)
	jsr ortho_gem
	lea 12(%sp),%sp
	movem.l (%sp)+,%d1-%d2/%a0-%a2
	move.w (%sp)+,%ccr
	rts
	.size ortho_gem_trap,.-ortho_gem_trap
	| TRAP #14 miss. USP contains the synthetic return PC and then the opcode.
	.globl ortho_xbios_trap
	.type ortho_xbios_trap,@function
ortho_xbios_trap:
	move.w %ccr,-(%sp)
	moveq #0,%d0
	move.w 6(%sp),%d0
	cmpi.w #TOS_XBIOS_KEYTBL,%d0
	bne.s .Lxbios_return	| Keep the ordinary XBIOS miss result.
	move.l #tos_default_keytbl,%d0
.Lxbios_return:
	move.w (%sp)+,%ccr
	rts
	.size ortho_xbios_trap,.-ortho_xbios_trap

	| Stop using the guest stack before entering Musashi. The restore block
	| is written just below the resulting USP before this bridge unmaps itself.
ortho_virtual_trap:
	move.l %sp,%a1
	move.l %a1,-(%sp)
	move.l %a0,-(%sp)
	jsr ortho_virtual_prepare
	addq.l #8,%sp
	tst.l %d0
	beq.s .Lvirtual_restore
	move.l %d0,%a0
	lea VIRTUAL_REGION_BYTES(%a0),%sp
	move.l %a0,-(%sp)
	jsr ortho_virtual_run
	move.l (%sp),%a0
	move.l %d0,%sp
	move.l #VIRTUAL_REGION_BYTES,-(%sp)
	move.l %a0,-(%sp)
	move.w #0x17f,-(%sp)	| Munmap
	trap #1
	lea 10(%sp),%sp
.Lvirtual_restore:
	movem.l (%sp)+,%d0-%d7/%a0-%a6
	move.w (%sp)+,%ccr
	rts

	| Reissue packed virtual system calls on the real user stack. The kernel
	| checks caller permissions exactly as for an original native trap.
	.globl ortho_virtual_host_trap
	.type ortho_virtual_host_trap,@function
ortho_virtual_host_trap:
	move.l 4(%sp),%d0	| class
	move.l 8(%sp),%a0	| 16 argument words
	lea 32(%a0),%a0
	.rept 8
	move.l -(%a0),-(%sp)
	.endr
	cmpi.w #13,%d0
	beq.s .Lvirtual_bios
	cmpi.w #14,%d0
	beq.s .Lvirtual_xbios
	trap #1
	bra.s .Lvirtual_host_return
.Lvirtual_bios:
	trap #13
	bra.s .Lvirtual_host_return
.Lvirtual_xbios:
	trap #14
.Lvirtual_host_return:
	lea 32(%sp),%sp
	rts
	.size ortho_virtual_host_trap,.-ortho_virtual_host_trap
	| Registers on entry are the original PRG registers. Decode the word
	| preceding the continuation installed by the generic A-line vector.
ortho_linea_trap:
	movea.l 26(%sp),%a1
	moveq #0,%d0
	move.w -2(%a1),%d0
	move.l %sp,%a1
	move.l %d0,-(%sp)
	move.l %a1,-(%sp)
	move.l %a0,-(%sp)
	jsr ortho_linea
	lea 12(%sp),%sp
	movem.l (%sp)+,%d0-%d2/%a0-%a2
	move.w (%sp)+,%ccr
	rts

	| The table returned in A2 consists entirely of user addresses. A caller
	| jumping through it has the same continuation as an inline A-line.
	.irp num,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
.Laline_\num:
	.word 0xa000+\num
	rts
	.endr
	.section .rodata
	.even
	.globl ortho_linea_entries
ortho_linea_entries:
	.irp num,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
	.long .Laline_\num
	.endr
	.section .note.GNU-stack,"",@progbits
