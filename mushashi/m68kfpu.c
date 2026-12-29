/*
 * 68881 coprocessor interface for Musashi 3.4. The condition table is
 * based on upstream Musashi's m68kfpu.c
 * (313ebf1bd9f4d0d93341eb5ce21fd8a119e9dbdd, MIT; see m68kcpu.c).
 * Arithmetic uses the bundled Musashi SoftFloat port.
 */
#include <stdint.h>
#include "m68kcpu.h"

enum {
	FP_N = 1u << 27, FP_Z = 1u << 26, FP_I = 1u << 25, FP_NAN = 1u << 24,
	FPU_EXP_MASK = 0x7fff, FPU_EXP_BIAS = 0x3fff,
	FPU_FLAG_SNAN = 0x40 /* Additional SoftFloat status bit for the 68881. */
};
#define FPU_INT_BIT UINT64_C(0x8000000000000000)

static int is_nan(floatx80 value)
{
	return (value.high & FPU_EXP_MASK) == FPU_EXP_MASK && (value.low << 1) != 0;
}

static void set_condition(floatx80 value)
{
	uint exp = value.high & FPU_EXP_MASK;
	uint bits = value.high & 0x8000 ? FP_N : 0;
	if (is_nan(value)) bits |= FP_NAN;
	else if (exp == FPU_EXP_MASK) bits |= FP_I;
	else if (!exp && !(value.low << 1)) bits |= FP_Z;
	m68ki_cpu.fpsr = (m68ki_cpu.fpsr & 0x00ffffff) | bits;
}

static void set_exceptions(void)
{
	uint flags = float_exception_flags;
	uint status = 0, accrued = 0;
	if (flags & FPU_FLAG_SNAN) { status |= 0x4000; accrued |= 0x80; }
	else if (flags & float_flag_invalid) { status |= 0x2000; accrued |= 0x80; }
	if (flags & float_flag_overflow) { status |= 0x1000; accrued |= 0x40; }
	if (flags & float_flag_underflow) { status |= 0x0800; accrued |= 0x20; }
	if (flags & float_flag_divbyzero) { status |= 0x0400; accrued |= 0x10; }
	if (flags & float_flag_inexact) { status |= 0x0200; accrued |= 0x08; }
	m68ki_cpu.fpsr = (m68ki_cpu.fpsr & ~0xff00u) | status | accrued;
}

static int test_condition(uint condition)
{
	uint cc = m68ki_cpu.fpsr;
	int nan = (cc & FP_NAN) != 0, zero = (cc & FP_Z) != 0;
	int negative = (cc & FP_N) != 0;
	int less = !nan && !zero && negative;
	int greater = !nan && !zero && !negative;
	/* The high bit selects signaling predicates with the same truth value. */
	if ((condition & 16) && nan)
		m68ki_cpu.fpsr |= 0x8080; /* BSUN and accrued invalid. */
	switch (condition & 15)
	{
	case 0: return 0;
	case 1: return zero;
	case 2: return greater;
	case 3: return greater || zero;
	case 4: return less;
	case 5: return less || zero;
	case 6: return less || greater;
	case 7: return !nan;
	case 8: return nan;
	case 9: return nan || zero;
	case 10: return nan || greater;
	case 11: return nan || greater || zero;
	case 12: return nan || less;
	case 13: return nan || less || zero;
	case 14: return !zero;
	default: return 1;
	}
}

static uint32_t memory_ea(uint ea, uint size)
{
	uint reg = ea & 7;
	uint step = size == 1 && reg == 7 ? 2 : size;
	switch (ea >> 3)
	{
	case 2: return REG_A[reg];
	case 3: {
		uint32_t address = REG_A[reg];
		REG_A[reg] = address + step;
		return address;
	}
	case 4: return REG_A[reg] -= step;
	case 5: return REG_A[reg] + MAKE_INT_16(m68ki_read_imm_16());
	case 6: return m68ki_get_ea_ix(REG_A[reg]);
	default:
		switch (reg)
		{
		case 0: return MAKE_INT_16(m68ki_read_imm_16());
		case 1: return m68ki_read_imm_32();
		case 2: return m68ki_get_ea_pcdi();
		default: return m68ki_get_ea_pcix();
		}
	}
}

static int is_memory_ea(uint ea, int writing)
{
	return ea >= 16 && ea < (writing ? 58u : 60u);
}

static uint32_t read_scalar(uint ea, uint size)
{
	if (ea < 8) return REG_D[ea];
	if (ea == 60) return size == 4 ? m68ki_read_imm_32() : m68ki_read_imm_16();
	uint32_t address = memory_ea(ea, size);
	if (size == 1) return m68ki_read_8(address);
	return size == 2 ? m68ki_read_16(address) : m68ki_read_32(address);
}

static void write_scalar_at(uint32_t address, uint size, uint32_t value)
{
	if (size == 1) m68ki_write_8(address, value & 0xff);
	else if (size == 2) m68ki_write_16(address, value & 0xffff);
	else m68ki_write_32(address, value);
}

static void write_scalar(uint ea, uint size, uint32_t value)
{
	if (ea < 8)
	{
		uint32_t mask = size == 1 ? 0xff : size == 2 ? 0xffff : UINT32_MAX;
		REG_D[ea] = (REG_D[ea] & ~mask) | (value & mask);
	}
	else
		write_scalar_at(memory_ea(ea, size), size, value);
}

static floatx80 read_extended(uint32_t address)
{
	floatx80 value;
	value.high = m68ki_read_16(address);
	value.low = (uint64_t)m68ki_read_32(address + 4) << 32;
	value.low |= m68ki_read_32(address + 8);
	return value;
}

static void write_extended(uint32_t address, floatx80 value)
{
	m68ki_write_32(address, (uint32_t)value.high << 16);
	m68ki_write_32(address + 4, value.low >> 32);
	m68ki_write_32(address + 8, (uint32_t)value.low);
}

static int read_operand(uint ea, uint format, floatx80 *value)
{
	if (!is_memory_ea(ea, 0) && ea != 60 && ea >= 8) return 0;
	switch (format)
	{
	case 0: *value = int32_to_floatx80((int32_t)read_scalar(ea, 4)); return 1;
	case 1: {
		uint32_t bits = read_scalar(ea, 4);
		if (float32_is_signaling_nan(bits)) float_raise(FPU_FLAG_SNAN);
		*value = float32_to_floatx80(bits);
		return 1;
	}
	case 2:
		if (ea < 8) return 0;
		if (ea == 60)
		{
			value->high = m68ki_read_imm_32() >> 16;
			value->low = (uint64_t)m68ki_read_imm_32() << 32;
			value->low |= m68ki_read_imm_32();
		}
		else
			*value = read_extended(memory_ea(ea, 12));
		return 1;
	case 4: *value = int32_to_floatx80((int16_t)read_scalar(ea, 2)); return 1;
	case 5: {
		if (ea < 8) return 0;
		uint64_t bits;
		if (ea == 60)
		{
			bits = (uint64_t)m68ki_read_imm_32() << 32;
			bits |= m68ki_read_imm_32();
		}
		else
		{
			uint32_t address = memory_ea(ea, 8);
			bits = (uint64_t)m68ki_read_32(address) << 32;
			bits |= m68ki_read_32(address + 4);
		}
		if (float64_is_signaling_nan(bits)) float_raise(FPU_FLAG_SNAN);
		*value = float64_to_floatx80(bits);
		return 1;
	}
	case 6: *value = int32_to_floatx80((int8_t)read_scalar(ea, 1)); return 1;
	default: return 0;
	}
}

static void write_integer(uint ea, uint size, floatx80 value)
{
	int32_t result = floatx80_to_int32(value);
	int32_t min = size == 1 ? INT8_MIN : size == 2 ? INT16_MIN : INT32_MIN;
	int32_t max = size == 1 ? INT8_MAX : size == 2 ? INT16_MAX : INT32_MAX;
	if (result < min || result > max)
	{
		float_raise(float_flag_invalid);
		result = result < min ? min : max;
	}
	write_scalar(ea, size, result);
}

static int write_operand(uint ea, uint format, floatx80 value)
{
	if (ea >= 8 && !is_memory_ea(ea, 1)) return 0;
	if (floatx80_is_signaling_nan(value))
	{
		float_raise(FPU_FLAG_SNAN);
		value.low |= UINT64_C(0x4000000000000000);
	}
	switch (format)
	{
	case 0: write_integer(ea, 4, value); return 1;
	case 1: write_scalar(ea, 4, floatx80_to_float32(value)); return 1;
	case 2:
		if (ea < 8) return 0;
		write_extended(memory_ea(ea, 12), value);
		return 1;
	case 4: write_integer(ea, 2, value); return 1;
	case 5: {
		if (ea < 8) return 0;
		uint64_t bits = floatx80_to_float64(value);
		uint32_t address = memory_ea(ea, 8);
		m68ki_write_32(address, bits >> 32);
		m68ki_write_32(address + 4, (uint32_t)bits);
		return 1;
	}
	case 6: write_integer(ea, 1, value); return 1;
	default: return 0;
	}
}

static int move_constant(uint id, floatx80 *value)
{
	/* 68881 ROM significands before rounding. Guard and sticky reproduce the
	 * rounding observed on hardware, including the ROM's transcendental values. */
	enum { EXACT, STICKY, GUARD_STICKY };
	static const struct {
		uint64_t significand;
		uint16_t exponent;
		uint8_t fraction;
	} rom[0x40] = {
		[0x00] = {UINT64_C(0xc90fdaa22168c234), 0x4000, GUARD_STICKY}, /* pi */
		[0x0b] = {UINT64_C(0x9a209a84fbcff798), 0x3ffd, STICKY}, /* log10(2) */
		[0x0c] = {UINT64_C(0xadf85458a2bb4a9b), 0x4000, STICKY}, /* e */
		[0x0d] = {UINT64_C(0xb8aa3b295c17f0bb), 0x3fff, GUARD_STICKY}, /* log2(e) */
		[0x0e] = {UINT64_C(0xde5bd8a937287195), 0x3ffd, EXACT}, /* log10(e) */
		[0x30] = {UINT64_C(0xb17217f7d1cf79ab), 0x3ffe, GUARD_STICKY}, /* ln(2) */
		[0x31] = {UINT64_C(0x935d8dddaaa8ac16), 0x4000, GUARD_STICKY}, /* ln(10) */
		[0x32] = {FPU_INT_BIT,                 0x3fff, EXACT}, /* 1 */
		[0x33] = {UINT64_C(0xa000000000000000), 0x4002, EXACT}, /* 10 */
		[0x34] = {UINT64_C(0xc800000000000000), 0x4005, EXACT}, /* 10^2 */
		[0x35] = {UINT64_C(0x9c40000000000000), 0x400c, EXACT},
		[0x36] = {UINT64_C(0xbebc200000000000), 0x4019, EXACT},
		[0x37] = {UINT64_C(0x8e1bc9bf04000000), 0x4034, EXACT},
		[0x38] = {UINT64_C(0x9dc5ada82b70b59d), 0x4069, GUARD_STICKY},
		[0x39] = {UINT64_C(0xc2781f49ffcfa6d5), 0x40d3, STICKY},
		[0x3a] = {UINT64_C(0x93ba47c980e98cdf), 0x41a8, GUARD_STICKY},
		[0x3b] = {UINT64_C(0xaa7eebfb9df9de8d), 0x4351, GUARD_STICKY},
		[0x3c] = {UINT64_C(0xe319a0aea60e91c6), 0x46a3, GUARD_STICKY},
		[0x3d] = {UINT64_C(0xc976758681750c17), 0x4d48, STICKY},
		[0x3e] = {UINT64_C(0x9e8b3b5dc53d5de4), 0x5a92, GUARD_STICKY},
		[0x3f] = {UINT64_C(0xc46052028a20979a), 0x7525, GUARD_STICKY}, /* 10^4096 */
	};
	if (id == 0x0f) { *value = (floatx80){0, 0}; return 1; }
	if (id >= sizeof(rom) / sizeof(rom[0]) || !rom[id].exponent) return 0;
	uint64_t extra = rom[id].fraction != EXACT;
	if (rom[id].fraction == GUARD_STICKY) extra |= FPU_INT_BIT;
	/* FMOVECR rounds the mantissa using FPCR's precision and direction,
	 * and reports INEX2 for discarded bits (MC68881/MC68882 UM, pp. 4-72, 6-15). */
	*value = roundAndPackFloatx80(floatx80_rounding_precision,
		0, rom[id].exponent, rom[id].significand, extra);
	return 1;
}

/* Normalize finite nonzero extended operands for FGETEXP/FGETMAN/FSCALE. */
static int normalize(floatx80 *value)
{
	int exp = value->high & FPU_EXP_MASK;
	if (!exp)
	{
		exp = 1;
		while (!(value->low & FPU_INT_BIT))
		{
			value->low <<= 1;
			exp--;
		}
	}
	return exp;
}

static floatx80 scale(floatx80 value, floatx80 source)
{
	if (is_nan(value) || is_nan(source)) return floatx80_add(value, source);
	if ((source.high & FPU_EXP_MASK) == FPU_EXP_MASK)
	{
		float_raise(float_flag_invalid);
		return (floatx80){FPU_EXP_MASK, UINT64_MAX};
	}
	if (!value.low || (value.high & FPU_EXP_MASK) == FPU_EXP_MASK) return value;

	/* Truncate the scale factor without reporting inexact for its fraction.
	 * A magnitude >= 2^31 is already beyond the full extended exponent span. */
	int scale_exp = (source.high & FPU_EXP_MASK) - FPU_EXP_BIAS;
	int64_t delta = 0;
	if (scale_exp >= 31) delta = INT64_C(1) << 31;
	else if (scale_exp >= 0) delta = source.low >> (63 - scale_exp);
	int64_t exp = normalize(&value) + (source.high & 0x8000 ? -delta : delta);
	/* At this point even the highest significand bit shifts below the
	 * guard bit. Keep it sticky so directed rounding can produce a subnormal. */
	if (exp < -64) exp = -64;
	if (exp > FPU_EXP_MASK) exp = FPU_EXP_MASK;
	return roundAndPackFloatx80(floatx80_rounding_precision,
		value.high >> 15, exp, value.low, 0);
}

static int arithmetic(uint ea, uint extension)
{
	uint dst = (extension >> 7) & 7;
	uint op = extension & 127;
	uint src = (extension >> 10) & 7;
	int constant = (extension & 0xfc00) == 0x5c00;
	floatx80 value = m68ki_cpu.fp[dst], source;
	if (constant)
	{
		if (!move_constant(op, &value)) return 0;
	}
	else
	{
		if (extension & 0x4000)
		{
			if (!read_operand(ea, src, &source)) return 0;
		}
		else
			source = m68ki_cpu.fp[src];
		int binary = (op >= 0x20 && op <= 0x28) || op == 0x38;
		if (floatx80_is_signaling_nan(source) ||
			(binary && floatx80_is_signaling_nan(value)))
			float_raise(FPU_FLAG_SNAN);
		switch (op)
		{
		case 0x00: value = source; break;
		case 0x01: value = floatx80_round_to_int(source); break;
		case 0x03:
			float_rounding_mode = float_round_to_zero;
			value = floatx80_round_to_int(source);
			break;
		case 0x04: value = floatx80_sqrt(source); break;
		case 0x18: value = source; value.high &= FPU_EXP_MASK; break;
		case 0x1a: value = source; value.high ^= 0x8000; break;
		case 0x1e:
		case 0x1f:
			value = source;
			if (source.low && (source.high & FPU_EXP_MASK) != FPU_EXP_MASK)
			{
				int exp = normalize(&value);
				if (op == 0x1e) value = int32_to_floatx80(exp - FPU_EXP_BIAS);
				else value.high = (value.high & 0x8000) | 0x3fff;
			}
			break;
		case 0x20: value = floatx80_div(value, source); break;
		case 0x22: value = floatx80_add(value, source); break;
		case 0x23: value = floatx80_mul(value, source); break;
		case 0x24:
			floatx80_rounding_precision = 32;
			value = floatx80_div(value, source);
			break;
		case 0x25: {
			uint8_t quotient;
			value = floatx80_rem(value, source, &quotient);
			m68ki_cpu.fpsr = (m68ki_cpu.fpsr & ~0x00ff0000u) | ((uint32_t)quotient << 16);
			break;
		}
		case 0x26: value = scale(value, source); break;
		case 0x27:
			floatx80_rounding_precision = 32;
			value = floatx80_mul(value, source);
			break;
		case 0x28: value = floatx80_sub(value, source); break;
		case 0x38:
			/* Compare without rounding or overflowing a subtraction. */
			m68ki_cpu.fpsr &= 0x00ffffff;
			if (is_nan(value) || is_nan(source)) m68ki_cpu.fpsr |= FP_NAN;
			else if (floatx80_eq(value, source)) m68ki_cpu.fpsr |= FP_Z;
			else if (floatx80_lt_quiet(value, source)) m68ki_cpu.fpsr |= FP_N;
			return 1;
		case 0x3a: set_condition(source); return 1;
		default: return 0;
		}
	}
	if (floatx80_is_signaling_nan(value)) value.low |= UINT64_C(0x4000000000000000);
	m68ki_cpu.fp[dst] = value;
	set_condition(value);
	return 1;
}

static int move_control(uint ea, uint extension)
{
	uint mask = (extension >> 10) & 7;
	int writing = (extension & 0x2000) != 0;
	uint *registers[] = {&m68ki_cpu.fpiar, &m68ki_cpu.fpsr, &m68ki_cpu.fpcr};
	uint count = !!(mask & 1) + !!(mask & 2) + !!(mask & 4);
	if (!count) return 0;
	if (ea < 16 || ea == 60)
	{
		if ((ea == 60 && writing) || (ea != 60 && count != 1) ||
			(ea >= 8 && ea < 16 && mask != 1)) return 0;
		for (uint i = 0; i < 3; i++)
			if (mask & (1u << i))
			{
				if (ea < 16)
				{
					if (writing) REG_DA[ea] = *registers[i];
					else *registers[i] = REG_DA[ea];
				}
				else
					*registers[i] = m68ki_read_imm_32();
			}
		return 1;
	}
	if (!is_memory_ea(ea, writing)) return 0;
	uint32_t address = memory_ea(ea, count * 4);
	for (int i = 2; i >= 0; i--)
		if (mask & (1u << i))
		{
			if (writing) m68ki_write_32(address, *registers[i]);
			else *registers[i] = m68ki_read_32(address);
			address += 4;
		}
	return 1;
}

static int move_registers(uint ea, uint extension)
{
	int writing = (extension & 0x2000) != 0;
	int predecrement = (ea >> 3) == 4;
	if (!is_memory_ea(ea, writing) || predecrement != !(extension & 0x1000)) return 0;
	if (predecrement && !writing) return 0;
	uint mask = (extension & 0x0800) ? (REG_D[(extension >> 4) & 7] & 0xff) : extension & 0xff;
	uint count = 0;
	for (uint bits = mask; bits; bits &= bits - 1) count++;
	uint32_t address = memory_ea(ea, count * 12);
	for (uint i = 0; i < 8; i++)
	{
		uint bit = predecrement ? i : 7 - i;
		if (!(mask & (1u << bit))) continue;
		if (writing) write_extended(address, m68ki_cpu.fp[i]);
		else m68ki_cpu.fp[i] = read_extended(address);
		address += 12;
	}
	return 1;
}

static int save_restore(uint ea, int restore)
{
	/* Both operations are privileged on the 68881 (Motorola PRM 6-11, 6-14). */
	if (!FLAG_S)
	{
		m68ki_exception_privilege_violation();
		return 1;
	}
	if (!is_memory_ea(ea, !restore) || ea < 16 || (restore && (ea >> 3) == 4))
		return 0;
	const uint32_t idle_frame = 0x1f180000; /* 68881 version and 24-byte payload. */
	if (restore)
	{
		uint32_t address = memory_ea(ea, 4);
		uint32_t frame = m68ki_read_32(address);
		if (!(frame >> 24)) m68k_reset_fpu();
		else if (frame == idle_frame)
		{
			if ((ea >> 3) == 3) REG_A[ea & 7] += 24;
			m68ki_cpu.fpu_idle = 1;
		}
		else return 0;
	}
	else
	{
		uint32_t address = memory_ea(ea, m68ki_cpu.fpu_idle ? 28 : 4);
		m68ki_write_32(address, m68ki_cpu.fpu_idle ? idle_frame : 0);
		if (m68ki_cpu.fpu_idle)
		{
			for (uint i = 4; i < 24; i += 4) m68ki_write_32(address + i, 0);
			m68ki_write_32(address + 24, 0x70000000);
		}
	}
	return 1;
}

static int condition_instruction(uint ea)
{
	uint condition = m68ki_read_imm_16();
	if (condition > 31) return 0;
	if (ea >= 8 && ea < 16) /* FDBcc */
	{
		uint32_t base = REG_PC;
		int16_t offset = m68ki_read_imm_16();
		if (!test_condition(condition))
		{
			uint reg = ea & 7;
			uint16_t value = REG_D[reg] - 1;
			REG_D[reg] = (REG_D[reg] & 0xffff0000) | value;
			if (value != 0xffff)
			{
				m68ki_trace_t0();
				m68ki_jump(base + offset);
			}
		}
		return 1;
	}
	if (ea >= 58 && ea <= 60) /* FTRAPcc */
	{
		if (ea == 58) m68ki_read_imm_16();
		if (ea == 59) m68ki_read_imm_32();
		if (test_condition(condition)) m68ki_exception_trap(EXCEPTION_TRAPV);
		return 1;
	}
	if (ea >= 8 && !is_memory_ea(ea, 1)) return 0;
	write_scalar(ea, 1, test_condition(condition) ? 0xff : 0);
	return 1;
}

int m68ki_fpu_execute(void)
{
	uint ea = REG_IR & 63;
	uint32_t next_pc = REG_PC;
	uint32_t saved_address_reg = REG_A[ea & 7];
	uint format = (REG_IR >> 6) & 7;
	int handled = 0;
	switch (format)
	{
	case 0: {
		uint extension = m68ki_read_imm_16();
		uint operation = extension >> 13;
		float_rounding_mode = (m68ki_cpu.fpcr >> 4) & 3;
		uint precision = (m68ki_cpu.fpcr >> 6) & 3;
		floatx80_rounding_precision = precision == 1 ? 32 : precision == 2 ? 64 : 80;
		float_exception_flags = 0;
		switch (operation)
		{
		case 0: case 2: handled = arithmetic(ea, extension); break;
		case 3: handled = write_operand(ea, (extension >> 10) & 7,
					m68ki_cpu.fp[(extension >> 7) & 7]); break;
		case 4: case 5: handled = move_control(ea, extension); break;
		case 6: case 7: handled = move_registers(ea, extension); break;
		default: break;
		}
		if (handled && operation <= 3)
		{
			m68ki_cpu.fpiar = REG_PPC;
			set_exceptions();
		}
		break;
	}
	case 1: handled = condition_instruction(ea); break;
	case 2: case 3:
		if (ea < 32)
		{
			int32_t offset = format == 2 ?
				(int16_t)m68ki_read_imm_16() : (int32_t)m68ki_read_imm_32();
			if (test_condition(ea))
			{
				m68ki_trace_t0();
				m68ki_jump(next_pc + offset);
			}
			handled = 1;
		}
		break;
	case 4: case 5: handled = save_restore(ea, format == 5); break;
	default: break;
	}
	if (!handled)
	{
		REG_A[ea & 7] = saved_address_reg;
		m68ki_jump(next_pc);
		return 0;
	}
	if (format < 4) m68ki_cpu.fpu_idle = 1;
	USE_CYCLES(8);
	return 1;
}
