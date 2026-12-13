#pragma once

#include <stdint.h>
#include "mushashi/m68k.h"

enum { GUEST_SR_SUPERVISOR = 0x2000, GUEST_SUPER_DEPTH = 16 };

struct guest_supervisor_frame {
	uint32_t pc, sr, sp;
};

static inline struct guest_supervisor_frame guest_supervisor_save(void)
{
	return (struct guest_supervisor_frame){
		m68k_get_reg(NULL, M68K_REG_PC), m68k_get_reg(NULL, M68K_REG_SR),
		m68k_get_reg(NULL, M68K_REG_SP)
	};
}

static inline void guest_supervisor_restore(struct guest_supervisor_frame frame)
{
	m68k_set_reg(M68K_REG_SR, frame.sr);
	m68k_set_reg(M68K_REG_SP, frame.sp);
	m68k_set_reg(M68K_REG_PC, frame.pc);
}

/* Preserve the active TOS stack on Super(0) and on return to user mode. */
static inline int32_t guest_supervisor_switch(uint32_t stack)
{
	uint32_t sr = m68k_get_reg(NULL, M68K_REG_SR);
	if (stack == 1) return sr & GUEST_SR_SUPERVISOR ? -1 : 0;
	uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
	uint32_t old = m68k_get_reg(NULL, M68K_REG_ISP);
	if (sr & GUEST_SR_SUPERVISOR) {
		m68k_set_reg(M68K_REG_USP, sp);
		m68k_set_reg(M68K_REG_SR, sr & ~GUEST_SR_SUPERVISOR);
		m68k_set_reg(M68K_REG_ISP, stack ? stack : old);
	} else {
		m68k_set_reg(M68K_REG_SR, sr | GUEST_SR_SUPERVISOR);
		m68k_set_reg(M68K_REG_SP, stack ? stack : sp);
	}
	return old;
}
