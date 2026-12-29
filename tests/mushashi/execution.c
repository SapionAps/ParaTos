#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "m68k.h"

#define CODE 0x200
#define HANDLER 0x400
#define STACK 0x800

static _Alignas(4) uint8_t ram[0x1000];
uint8_t *memory = ram;
static unsigned host_traps;

void dispatch_gemdos_trap(void)
{
	host_traps++;
	m68k_end_timeslice();
	m68k_modify_timeslice(1000);
	assert(m68k_cycles_remaining() == 0);
}

void dispatch_gem_trap(void) { assert(0); }
void dispatch_bios_trap(void) { assert(0); }
void dispatch_xbios_trap(void) { assert(0); }
void dispatch_line_a(void) { assert(0); }
void dispatch_line_f(void) { assert(0); }

static unsigned reg(m68k_register_t which)
{
	return m68k_get_reg(NULL, which);
}

static void start(unsigned cpu, const uint16_t *words, size_t count)
{
	memset(ram, 0, sizeof(ram));
	for (size_t i = 0; i < count; ++i)
		m68k_write_memory_16(CODE + 2 * i, words[i]);
	m68k_set_cpu_type(cpu);
	m68k_pulse_reset();
	m68k_set_irq(0);
	m68k_set_reg(M68K_REG_SR, 0x2700);
	m68k_set_reg(M68K_REG_SP, STACK);
	m68k_set_reg(M68K_REG_PC, CODE);
}

static void step(int cycles)
{
	assert(m68k_execute(1) == (M68K_EMULATE_TIMING ? cycles : 1));
	assert(m68k_cycles_run() == (M68K_EMULATE_TIMING ? cycles : 1));
}

static void arithmetic_and_memory(void)
{
	const uint16_t words[] = {
		0x7003,         /* moveq #3,d0 */
		0xe548,         /* lsl.w #2,d0 */
		0xe368,         /* lsl.w d1,d0 */
		0x7200,         /* moveq #0,d1 */
		0x6602,         /* bne.s +2 */
		0x6702,         /* beq.s +2 */
		0x70ff,         /* moveq #-1,d0 (skipped) */
		0x2430, 0x0004, /* move.l 4(a0,d0.w),d2 */
		0x48e0, 0xc000, /* movem.l d0-d1,-(a0) */
		0x4cd8, 0x000c, /* movem.l (a0)+,d2-d3 */
		0x60fe,         /* bra.s to self */
	};
	start(M68K_CPU_TYPE_68000, words, sizeof(words) / sizeof(words[0]));
	m68k_set_reg(M68K_REG_D1, 1);
	m68k_set_reg(M68K_REG_A0, 0x600);
	m68k_write_memory_32(0x61c, 0xdeadbeef);
	step(4);
	step(10);
	step(8);
	step(4);
	step(8);
	assert(reg(M68K_REG_PC) == CODE + 10);
	step(10);
	assert(reg(M68K_REG_PC) == CODE + 14);
	step(18);
	assert(reg(M68K_REG_D2) == 0xdeadbeef);
	step(24);
	assert(reg(M68K_REG_A0) == 0x5f8);
	assert(m68k_read_memory_32(0x5f8) == 24);
	assert(m68k_read_memory_32(0x5fc) == 0);
	step(28);
	assert(reg(M68K_REG_D2) == 24);
	assert(reg(M68K_REG_D3) == 0);
	assert(reg(M68K_REG_A0) == 0x600);
	assert(m68k_execute(99) == (M68K_EMULATE_TIMING ? 100 : 99));
	assert(reg(M68K_REG_PC) == CODE + 26);
}

static void exceptions(void)
{
	const uint16_t words[] = {0x4e40, 0x4afc}; /* trap #0; illegal */
	start(M68K_CPU_TYPE_68000, words, sizeof(words) / sizeof(words[0]));
	m68k_write_memory_32(32 * 4, HANDLER);
	m68k_write_memory_32(4 * 4, HANDLER + 2);
	m68k_write_memory_16(HANDLER, 0x4e73); /* rte */
	step(38); /* Baseline includes the trap opcode and exception costs. */
	assert(reg(M68K_REG_PC) == HANDLER);
	assert(reg(M68K_REG_SP) == STACK - 6);
	assert(m68k_read_memory_16(STACK - 6) == 0x2700);
	assert(m68k_read_memory_32(STACK - 4) == CODE + 2);
	step(20);
	assert(reg(M68K_REG_SP) == STACK);
	step(34);
	assert(reg(M68K_REG_PC) == HANDLER + 2);
	assert(m68k_read_memory_32(STACK - 4) == CODE + 2);

	const uint16_t extb[] = {0x49c4}; /* extb.l d4 (68020+) */
	start(M68K_CPU_TYPE_68000, extb, 1);
	m68k_write_memory_32(4 * 4, HANDLER);
	step(34);
	assert(reg(M68K_REG_PC) == HANDLER);
	start(M68K_CPU_TYPE_68020, extb, 1);
	m68k_set_reg(M68K_REG_D4, 0x88888880);
	step(4);
	assert(reg(M68K_REG_D4) == 0xffffff80);
}

static void scaled_pc_indexed_jump(void)
{
	/* jmp (18,pc,d1.l*2), the instruction from NemBench's startup. */
	const uint16_t words[] = {0x4efb, 0x1a12};
	start(M68K_CPU_TYPE_68020, words, 2);
	m68k_set_reg(M68K_REG_D1, 0xfffffffd);
	step(7);
	assert(reg(M68K_REG_PC) == CODE + 2 + 18 - 6);

	start(M68K_CPU_TYPE_68000, words, 2);
	m68k_set_reg(M68K_REG_D1, 0xfffffffc);
	step(14);
	assert(reg(M68K_REG_PC) == CODE + 2 + 18 - 4);
}

static void full_indexed_address(void)
{
	/* move.l ([16,a0,d0.w*4],4),d2 */
	const uint16_t words[] = {0x2430, 0x0522, 0x0010, 0x0004};
	start(M68K_CPU_TYPE_68020, words, sizeof(words) / sizeof(words[0]));
	m68k_set_reg(M68K_REG_A0, 0x600);
	m68k_set_reg(M68K_REG_D0, 3);
	m68k_write_memory_32(0x61c, 0x640);
	m68k_write_memory_32(0x644, 0x89abcdef);
	step(18);
	assert(reg(M68K_REG_D2) == 0x89abcdef);
	assert(reg(M68K_REG_PC) == CODE + 8);
}

static void trapv_68020_frame(void)
{
	const uint16_t words[] = {0x4e76}; /* trapv */
	start(M68K_CPU_TYPE_68020, words, 1);
	m68k_write_memory_32(7 * 4, HANDLER);
	m68k_set_reg(M68K_REG_SR, 0x2702);
	step(24);
	assert(reg(M68K_REG_PC) == HANDLER);
	assert(reg(M68K_REG_SP) == STACK - 12);
	assert(m68k_read_memory_16(STACK - 12) == 0x2702);
	assert(m68k_read_memory_32(STACK - 10) == CODE + 2);
	assert(m68k_read_memory_16(STACK - 6) == 0x201c);
	assert(m68k_read_memory_32(STACK - 4) == CODE);
}

static void fpu_68020(void)
{
	const uint16_t words[] = {
		0xf200, 0x4000, /* fmove.l d0,fp0 */
		0xf201, 0x4080, /* fmove.l d1,fp1 */
		0xf200, 0x0423, /* fmul.x fp1,fp0 */
		0xf227, 0xe003, /* fmovem.x fp0-fp1,-(sp) */
		0xf202, 0x4000, /* fmove.l d2,fp0 */
		0xf202, 0x4080, /* fmove.l d2,fp1 */
		0xf21f, 0xd0c0, /* fmovem.x (sp)+,fp0-fp1 */
		0xf203, 0x6000, /* fmove.l fp0,d3 */
		0xf204, 0x6080, /* fmove.l fp1,d4 */
		0xf200, 0x00b8, /* fcmp.x fp0,fp1 */
		0xf294, 0x0004, /* fblt past the next instruction */
		0x76ff,         /* moveq #-1,d3 (skipped) */
		0xf327,         /* fsave -(sp) */
		0xf35f,         /* frestore (sp)+ */
		0xf280, 0x0000, /* fnop */
	};
	start(M68K_CPU_TYPE_68020, words, sizeof(words) / sizeof(words[0]));
	m68k_set_reg(M68K_REG_D0, 3);
	m68k_set_reg(M68K_REG_D1, 4);
	m68k_set_reg(M68K_REG_D2, 0);
	for (int i = 0; i < 3; i++) m68k_execute(1);
	void *context = malloc(m68k_context_size());
	assert(context);
	m68k_get_context(context);
	m68k_pulse_reset();
	m68k_set_context(context);
	free(context);
	for (int i = 0; i < 8; i++) m68k_execute(1);
	assert(reg(M68K_REG_PC) == CODE + 46);
	assert(reg(M68K_REG_SP) == STACK);
	assert(reg(M68K_REG_D3) == 12 && reg(M68K_REG_D4) == 4);
	m68k_execute(1);
	assert(reg(M68K_REG_SP) == STACK - 28);
	assert(m68k_read_memory_32(STACK - 28) == 0x1f180000);
	m68k_execute(1);
	assert(reg(M68K_REG_SP) == STACK);
	m68k_execute(1);
	assert(reg(M68K_REG_PC) == CODE + sizeof(words));
}

static void fpu_privileged_frames(void)
{
	const uint16_t ops[] = {0xf327, 0xf35f}; /* fsave -(sp); frestore (sp)+ */
	for (unsigned i = 0; i < sizeof(ops) / sizeof(ops[0]); ++i)
	{
		start(M68K_CPU_TYPE_68020, &ops[i], 1);
		m68k_write_memory_32(8 * 4, HANDLER);
		m68k_set_reg(M68K_REG_USP, STACK - 0x100);
		m68k_set_reg(M68K_REG_SR, 0);
		m68k_execute(1);
		assert(reg(M68K_REG_PC) == HANDLER);
		assert(reg(M68K_REG_USP) == STACK - 0x100);
	}
}

static void run_fpu(uint16_t extension, uint32_t d0, m68k_fpu_state *state)
{
	const uint16_t words[] = {0xf200, extension};
	start(M68K_CPU_TYPE_68020, words, 2);
	m68k_set_reg(M68K_REG_D0, d0);
	m68k_set_fpu_state(state);
	m68k_execute(1);
	assert(reg(M68K_REG_PC) == CODE + sizeof(words));
	m68k_get_fpu_state(state);
}

static void fpu_scale(void)
{
	const m68k_fpu_state extreme = {.fp = {
		{0x7ffe, UINT64_C(0x8000000000000000)}, /* 2^16383 */
		{0xc00e, UINT64_C(0x9c40000000000000)}, /* -40000 */
	}};
	m68k_fpu_state state = extreme;
	run_fpu(0x0426, 0, &state); /* fscale.x fp1,fp0 */
	assert(state.fp[0].sign_exponent == 0 && state.fp[0].significand == 0);
	assert((state.fpsr & 0x0aff) == 0x0a28);

	state = extreme;
	state.fp[0].sign_exponent = 1; /* smallest normal, scaled by -32768 */
	state.fp[1].significand = UINT64_C(0x8000000000000000);
	state.fpcr = 0x30; /* round up */
	run_fpu(0x0426, 0, &state);
	assert(state.fp[0].sign_exponent == 0 && state.fp[0].significand == 1);
	assert((state.fpsr & 0x0aff) == 0x0a28);

	state = extreme;
	state.fp[1].significand = UINT64_C(0x8000000000000000);
	run_fpu(0x0426, 0, &state);
	assert(state.fp[0].sign_exponent == 0);
	assert(state.fp[0].significand == UINT64_C(0x1000000000000000));
	assert(!(state.fpsr & 0xff00));
}

static void fpu_constants(void)
{
	m68k_fpu_state state = {0};
	run_fpu(0x5c3f, 0, &state); /* fmovecr.x #$3f,fp0 */
	assert(state.fp[0].sign_exponent == 0x7525);
	assert(state.fp[0].significand == UINT64_C(0xc46052028a20979b));
	assert((state.fpsr & 0xffff) == 0x0208);

	state.fpcr = 0x10; /* round toward zero at extended precision */
	run_fpu(0x5c3f, 0, &state);
	assert(state.fp[0].significand == UINT64_C(0xc46052028a20979a));

	state.fpcr = 0x70; /* round up at single precision, keep extended exponent */
	run_fpu(0x5c3f, 0, &state);
	assert(state.fp[0].sign_exponent == 0x7525);
	assert(state.fp[0].significand == UINT64_C(0xc460530000000000));

	/* 10^16 fits a double mantissa exactly. Single precision rounds it and
	 * sets both INEX2 and accrued inexact, preserving the quotient byte. */
	state.fpcr = 0x80; /* nearest, double precision */
	state.fpsr = 0x015a0280; /* previous NAN, quotient, INEX2 and accrued invalid */
	run_fpu(0x5c37, 0, &state); /* fmovecr.x #$37,fp0 */
	assert(state.fp[0].sign_exponent == 0x4034);
	assert(state.fp[0].significand == UINT64_C(0x8e1bc9bf04000000));
	assert(state.fpsr == 0x005a0080);

	state.fpcr = 0x40; /* nearest, single precision */
	run_fpu(0x5c37, 0, &state);
	assert(state.fp[0].sign_exponent == 0x4034);
	assert(state.fp[0].significand == UINT64_C(0x8e1bca0000000000));
	assert(state.fpsr == 0x005a0288);
}

static void fpu_remainder(void)
{
	m68k_fpu_state state = {.fp = {
		{0x4001, UINT64_C(0xe000000000000000)}, /* 7 */
		{0x4000, UINT64_C(0x8000000000000000)}, /* 2 */
	}};
	run_fpu(0x0425, 0, &state); /* frem.x fp1,fp0 */
	assert((state.fpsr >> 16 & 0xff) == 4);
	assert(state.fp[0].sign_exponent == 0xbfff);
	assert(state.fp[0].significand == UINT64_C(0x8000000000000000));

	state.fp[0].sign_exponent = 0xc001; /* -7 */
	state.fp[0].significand = UINT64_C(0xe000000000000000);
	run_fpu(0x0425, 0, &state);
	assert((state.fpsr >> 16 & 0xff) == 0x84);
	assert(state.fp[0].sign_exponent == 0x3fff);

	state.fp[0].sign_exponent = 0x4040; /* 2^65 exercises chunked division. */
	state.fp[0].significand = UINT64_C(0x8000000000000000);
	state.fp[1].significand = UINT64_C(0xc000000000000000); /* 3 */
	run_fpu(0x0425, 0, &state);
	assert((state.fpsr >> 16 & 0xff) == 43);
	assert(state.fp[0].sign_exponent == 0xbfff);
}

static void fpu_signaling_nan(void)
{
	m68k_fpu_state state = {.fp = {
		{0x3fff, UINT64_C(0x8000000000000000)}, /* 1 */
		{0x7fff, UINT64_C(0x8000000000000001)}, /* signaling NaN */
	}};
	run_fpu(0x0438, 0, &state); /* fcmp.x fp1,fp0 */
	assert(state.fpsr == 0x01004080);
	assert(state.fp[0].sign_exponent == 0x3fff);

	run_fpu(0x0422, 0, &state); /* fadd.x fp1,fp0 */
	assert(state.fpsr == 0x01004080);
	assert(state.fp[0].significand == UINT64_C(0xc000000000000001));

	state.fpsr = 0;
	state.fp[0].sign_exponent = 0x3fff;
	state.fp[0].significand = UINT64_C(0x8000000000000000);
	run_fpu(0x4422, 0x7f800001, &state); /* fadd.s d0,fp0 */
	assert(state.fpsr == 0x01004080);

	state.fpsr = 0;
	state.fp[1].significand = UINT64_C(0x8000000000000000); /* infinity */
	state.fp[0].significand = UINT64_C(0x8000000000000000);
	run_fpu(0x0428, 0, &state); /* infinity - infinity */
	assert((state.fpsr & 0xffff) == 0x2080);
}

static void stop_and_interrupt(void)
{
	const uint16_t words[] = {0x4e72, 0x2000, 0x4e71}; /* stop #$2000; nop */
	start(M68K_CPU_TYPE_68000, words, sizeof(words) / sizeof(words[0]));
	m68k_write_memory_32((24 + 3) * 4, HANDLER);
	m68k_write_memory_16(HANDLER, 0x4e73); /* rte */
	assert(m68k_execute(100) == (M68K_EMULATE_TIMING ? 104 : 1));
	assert(m68k_execute(100) == (M68K_EMULATE_TIMING ? 100 : 0));
	assert(reg(M68K_REG_PC) == CODE + 4);
	m68k_set_irq(3);
	assert(reg(M68K_REG_PC) == HANDLER);
	assert(m68k_read_memory_32(STACK - 4) == CODE + 4);
	step(44 + 20); /* interrupt entry is charged to the next slice */
	assert(reg(M68K_REG_PC) == CODE + 4);
	assert(reg(M68K_REG_SP) == STACK);
	m68k_pulse_halt();
	assert(m68k_execute(10) == (M68K_EMULATE_TIMING ? 10 : 0));
	assert(reg(M68K_REG_PC) == CODE + 4);
	m68k_pulse_reset();
	step(4);
	assert(reg(M68K_REG_PC) == CODE + 6);
}

static void timeslice(void)
{
	const uint16_t words[] = {0x4e71, 0x4e41, 0x4e71}; /* nop; trap #1; nop */
	start(M68K_CPU_TYPE_68000, words, sizeof(words) / sizeof(words[0]));
	assert(m68k_execute(0) == 0);
	assert(m68k_execute(-1) == 0);
	assert(reg(M68K_REG_PC) == CODE);
	assert(m68k_execute(100) == (M68K_EMULATE_TIMING ? 42 : 2));
	assert(host_traps == 1);
	assert(reg(M68K_REG_PC) == CODE + 4);
	assert(m68k_cycles_remaining() == 0);
	assert(m68k_cycles_run() == (M68K_EMULATE_TIMING ? 42 : 2));
	step(4);
}

#if M68K_EMULATE_ADDRESS_ERROR
static void address_error(void)
{
	const uint16_t words[] = {0x3010}; /* move.w (a0),d0 */
	start(M68K_CPU_TYPE_68000, words, 1);
	m68k_set_reg(M68K_REG_A0, 0x601);
	m68k_write_memory_32(3 * 4, HANDLER);
	m68k_write_memory_16(HANDLER, 0x4e71); /* nop */
	assert(m68k_execute(1) == (M68K_EMULATE_TIMING ? 46 : 1));
	assert(reg(M68K_REG_PC) == HANDLER + (M68K_EMULATE_TIMING ? 2 : 0));
	assert(reg(M68K_REG_SP) == STACK - 14);
	assert(m68k_read_memory_32(STACK - 12) == 0x601);
	assert(m68k_read_memory_16(STACK - 8) == 0x3010);
}
#endif

#if M68K_EMULATE_TRACE
static void trace_exception(void)
{
	const uint16_t words[] = {0x4e71}; /* nop */
	start(M68K_CPU_TYPE_68000, words, 1);
	m68k_write_memory_32(9 * 4, HANDLER);
	m68k_set_reg(M68K_REG_SR, 0xa700);
	step(4 + 34);
	assert(reg(M68K_REG_PC) == HANDLER);
	assert(m68k_read_memory_16(STACK - 6) == 0xa700);
	assert(m68k_read_memory_32(STACK - 4) == CODE + 2);
}
#endif

#if M68K_INSTRUCTION_HOOK
static unsigned hooks;

static void instruction_hook(void)
{
	++hooks;
	if (hooks == 1)
		m68k_modify_timeslice(M68K_EMULATE_TIMING ? 4 : 1);
	else if (hooks == 2)
	{
		m68k_end_timeslice();
		m68k_modify_timeslice(1000);
	}
}

static void hook_timeslice(void)
{
	const uint16_t words[] = {0x4e71, 0x4e71}; /* nop; nop */
	start(M68K_CPU_TYPE_68000, words, 2);
	m68k_set_instr_hook_callback(instruction_hook);
	step(4);
	assert(hooks == 2);
	assert(reg(M68K_REG_PC) == CODE + 2);
	m68k_set_instr_hook_callback(NULL);
}
#endif

int main(void)
{
	m68k_init();
	arithmetic_and_memory();
	exceptions();
	scaled_pc_indexed_jump();
	full_indexed_address();
	trapv_68020_frame();
	fpu_68020();
	fpu_privileged_frames();
	fpu_scale();
	fpu_constants();
	fpu_remainder();
	fpu_signaling_nan();
	stop_and_interrupt();
	timeslice();
#if M68K_EMULATE_ADDRESS_ERROR
	address_error();
#endif
#if M68K_EMULATE_TRACE
	trace_exception();
#endif
#if M68K_INSTRUCTION_HOOK
	hook_timeslice();
#endif
	return 0;
}
