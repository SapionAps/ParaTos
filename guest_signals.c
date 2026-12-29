#include <stdlib.h>

#include "m68k.h"
#include "guest_signals.h"
#include "tos_errors.h"

enum { SIGNAL_GATE = 0x8010, FRAME_BYTES = 28, ACTION_BYTES = 10, MAX_DEPTH = 16 };

struct guest_signal_frame {
	struct guest_signal_frame *previous;
	uint32_t regs[16], pc, sr, usp, isp, msp, mask;
	m68k_fpu_state fpu;
};

static uint32_t bit(int signal)
{
	return UINT32_C(1) << signal;
}

static int32_t install(guest_signals *state, const guest_signal_ops *ops, int signal,
	guest_signal_action action)
{
	if (signal == GUEST_SIGKILL || signal == GUEST_SIGSTOP) return TOS_EACCDN;
	if (action.handler > 1 && ((action.handler & 1) || !ops->range(action.handler, 2)))
		return TOS_EIMBA;
	action.mask &= ~(bit(GUEST_SIGKILL) | bit(GUEST_SIGSTOP) | 1);
	action.flags &= GUEST_SA_NOCLDSTOP | GUEST_SA_NODEFER | GUEST_SA_RESETHAND;
	int32_t error = ops->install(signal, &action);
	if (!error) state->actions[signal] = action;
	return error;
}

int32_t guest_signal_set(guest_signals *state, const guest_signal_ops *ops,
	int16_t signal, uint32_t handler)
{
	if (signal <= 0 || signal >= GUEST_NSIG) return TOS_EBADARG;
	uint32_t previous = state->actions[signal].handler;
	int32_t error = install(state, ops, signal, (guest_signal_action){ .handler = handler });
	return error ? error : (int32_t)previous;
}

int32_t guest_signal_action_call(guest_signals *state, const guest_signal_ops *ops,
	int16_t signal, uint32_t input, uint32_t output)
{
	if (signal <= 0 || signal >= GUEST_NSIG) return TOS_EBADARG;
	if ((input && !ops->range(input, ACTION_BYTES)) || (output && !ops->range(output, ACTION_BYTES)))
		return TOS_EIMBA;
	guest_signal_action previous = state->actions[signal];
	if (input)
	{
		guest_signal_action next = { m68k_read_memory_32(input), m68k_read_memory_32(input + 4),
			m68k_read_memory_16(input + 8) };
		int32_t error = install(state, ops, signal, next);
		if (error) return error;
	}
	if (output)
	{
		m68k_write_memory_32(output, previous.handler);
		m68k_write_memory_32(output + 4, previous.mask);
		m68k_write_memory_16(output + 8, previous.flags);
	}
	return 0;
}

void guest_signal_discard(guest_signals *state)
{
	while (state->frame)
	{
		struct guest_signal_frame *frame = state->frame;
		state->frame = frame->previous;
		free(frame);
	}
	state->depth = 0;
}

int guest_signal_deliver(guest_signals *state, const guest_signal_ops *ops, int signal, uint32_t mask)
{
	guest_signal_action action = state->actions[signal];
	if (action.handler <= 1) return 0;
	uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
	if (state->depth == MAX_DEPTH || sp < FRAME_BYTES || (sp & 1) ||
		!ops->range(sp - FRAME_BYTES, FRAME_BYTES))
		return -1;
	struct guest_signal_frame *frame = malloc(sizeof(*frame));
	if (!frame) return -1;
	/* UINT32_MAX is the backend's mask-query token. Capture the old mask
	 * before a one-shot reset can unblock the signal being installed. */
	frame->mask = ops->mask(UINT32_MAX);
	for (unsigned int i = 0; i < 16; i++) frame->regs[i] = m68k_get_reg(NULL, M68K_REG_D0 + i);
	frame->pc = m68k_get_reg(NULL, M68K_REG_PC);
	frame->sr = m68k_get_reg(NULL, M68K_REG_SR);
	frame->usp = m68k_get_reg(NULL, M68K_REG_USP);
	frame->isp = m68k_get_reg(NULL, M68K_REG_ISP);
	frame->msp = m68k_get_reg(NULL, M68K_REG_MSP);
	m68k_get_fpu_state(&frame->fpu);
	frame->previous = state->frame;
	state->frame = frame;
	state->depth++;
	if (action.flags & GUEST_SA_RESETHAND)
	{
		guest_signal_action reset = action;
		reset.handler = 0;
		reset.flags &= ~GUEST_SA_RESETHAND;
		if (install(state, ops, signal, reset))
		{
			state->frame = frame->previous;
			state->depth--;
			free(frame);
			return -1;
		}
	}
	ops->mask(mask | action.mask |
		((action.flags & GUEST_SA_NODEFER) ? 0 : bit(signal)));

	/* Guest-visible 68k handler arguments and context are observational.
	 * The continuation itself stays in the emulator-owned frame. */
	sp -= FRAME_BYTES;
	m68k_write_memory_16(SIGNAL_GATE, 0x3f3c); /* move.w #Psigreturn,-(sp) */
	m68k_write_memory_16(SIGNAL_GATE + 2, 0x011a);
	m68k_write_memory_16(SIGNAL_GATE + 4, 0x4e41); /* trap #1 */
	m68k_write_memory_32(sp, SIGNAL_GATE);
	m68k_write_memory_32(sp + 4, signal);
	m68k_write_memory_32(sp + 8, 0);
	m68k_write_memory_32(sp + 12, sp + 16);
	m68k_write_memory_32(sp + 16, frame->pc);
	m68k_write_memory_32(sp + 20, frame->regs[15]);
	m68k_write_memory_16(sp + 24, frame->sr);
	m68k_write_memory_16(sp + 26, 0);
	m68k_set_reg(M68K_REG_SR, frame->sr & ~0xc000);
	m68k_set_reg(M68K_REG_SP, sp);
	m68k_set_reg(M68K_REG_PC, action.handler);
	return 1;
}

int guest_signal_return(guest_signals *state, const guest_signal_ops *ops)
{
	struct guest_signal_frame *frame = state->frame;
	if (!frame) return TOS_EACCDN;
	if (m68k_get_reg(NULL, M68K_REG_PC) != SIGNAL_GATE + 6)
	{
		while (frame->previous) frame = frame->previous;
		ops->mask(frame->mask);
		guest_signal_discard(state);
		return 0;
	}
	ops->mask(frame->mask);
	m68k_set_reg(M68K_REG_SR, frame->sr);
	m68k_set_reg(M68K_REG_USP, frame->usp);
	m68k_set_reg(M68K_REG_ISP, frame->isp);
	m68k_set_reg(M68K_REG_MSP, frame->msp);
	for (unsigned int i = 0; i < 16; i++) m68k_set_reg(M68K_REG_D0 + i, frame->regs[i]);
	m68k_set_reg(M68K_REG_PC, frame->pc);
	m68k_set_fpu_state(&frame->fpu);
	state->frame = frame->previous;
	state->depth--;
	free(frame);
	return 1;
}
