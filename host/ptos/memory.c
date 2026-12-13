#include <string.h>
#include "host.h"
#include "memory.h"
#include "tasks.h"
#include "m68k.h"

#define IKBD_ACIA_STATUS UINT32_C(0xfffffc00)
#define IKBD_ACIA_DATA UINT32_C(0xfffffc02)

const uint32_t ptos_direct_ram_start = PTOS_ALLOC_START;
static uint8_t low[PTOS_RAM_START];
static int mapped;

/* Only scalar system variables with a guest-compatible meaning are live.
 * Pointer-bearing fields and vectors stay in the guest-local shadow. */
static const struct { uint16_t address; uint8_t width; } live[] = {
	{0x43e, 2}, {0x440, 2}, {0x442, 2}, {0x444, 2}, {0x446, 2},
	{0x462, 4}, {0x466, 4}, {0x484, 1}, {0x4a6, 2}, {0x4ba, 4}
};

void ptos_memory_reset_low(void)
{
	memset(low, 0, sizeof(low));
	/* Guest memory limits and CPU identity must not describe the host. */
	m68k_write_memory_32(0x42e, PTOS_RAM_END); /* Physical RAM ceiling. */
	m68k_write_memory_32(0x432, PTOS_ALLOC_START);
	m68k_write_memory_32(0x436, PTOS_RAM_END); /* TPA ceiling below the image. */
	m68k_write_memory_32(0x5a0, 0x1000);
	m68k_write_memory_32(0x1000, 0x5f435055); /* _CPU = 68020 */
	m68k_write_memory_32(0x1004, 20);
	m68k_write_memory_32(0x1008, 0x5f465055); /* _FPU = none */
	m68k_write_memory_32(0x1010, 0);
	m68k_write_memory_32(0x1014, 3);
}

int32_t ptos_memory_init(void)
{
	if (mapped)
		return PTOS_EINVAL;
	/* These read modes and the scalar addresses in live[] are part of the
	 * required pTOS ABI. Check mode availability before interpreting raw
	 * long results, whose bits cannot distinguish counters from errors. */
	for (int mode = SSYSTEM_OP_GETLVAL; mode <= SSYSTEM_OP_GETBVAL; mode++)
	{
		int32_t result = ptos_call(GEMDOS_OP_SSYSTEM, SSYSTEM_OP_INQUIRE, mode, 0, 0);
		if (result < 0) return result;
	}
	uint32_t size = PTOS_RAM_END - PTOS_RAM_START;
	int32_t result = ptos_map(PTOS_RAM_START, size);
	if (result < 0)
		return result;
	if ((uint32_t)result != PTOS_RAM_START)
	{
		ptos_unmap((uint32_t)result, size);
		return PTOS_EIMBA;
	}
	mapped = 1;
	ptos_memory_reset_low();
	return 0;
}

void ptos_memory_destroy(void)
{
	if (mapped)
		ptos_unmap(PTOS_RAM_START, PTOS_RAM_END - PTOS_RAM_START);
	mapped = 0;
}

uint32_t ptos_guest_bytes(uint32_t address)
{
#ifdef PARATOS_NATIVE_AES
	return ptos_guest_bytes_for(ptos_task_aes_owner(), address);
}

uint32_t ptos_guest_bytes_for(const void *owner, uint32_t address)
{
	if (address >= PTOS_RAM_START && address < PTOS_SUPER_STACK_END)
		return PTOS_SUPER_STACK_END - address;
	if (address >= PTOS_SUPER_STACK_END && address < PTOS_ALLOC_START)
		return ptos_task_aes_stack_bytes(owner, address);
#endif
	if (address >= PTOS_RAM_START && address < PTOS_RAM_END)
		return PTOS_RAM_END - address;
	return 0;
}

int ptos_guest_range(uint32_t address, uint32_t length)
{
	uint32_t bytes = ptos_guest_bytes(address);
	return bytes && length <= bytes;
}

void *ptos_guest_buffer(uint32_t address, uint32_t length)
{
	if (!length) return (void *)(uintptr_t)address;
	if (!ptos_guest_range(address, length))
		ptos_fault(address, "buffer outside guest RAM");
	return (void *)(uintptr_t)address;
}

const char *ptos_guest_string(uint32_t address, uint32_t limit)
{
	if (!limit)
		ptos_fault(address, "empty string range");
	uint32_t count = ptos_guest_bytes(address);
	if (count > limit)
		count = limit;
	const char *s = ptos_guest_buffer(address, count);
	if (!count || !memchr(s, 0, count))
		ptos_fault(address, "unterminated guest string");
	return s;
}

static int width_mode(unsigned int width, int writing)
{
	if (writing)
		return width == 4 ? SSYSTEM_OP_SETLVAL : width == 2 ? SSYSTEM_OP_SETWVAL : SSYSTEM_OP_SETBVAL;
	return width == 4 ? SSYSTEM_OP_GETLVAL : width == 2 ? SSYSTEM_OP_GETWVAL : SSYSTEM_OP_GETBVAL;
}

int32_t ptos_low_read(uint32_t address, unsigned int width, uint32_t *value)
{
	if ((width != 1 && width != 2 && width != 4) || address >= sizeof(low) || width > sizeof(low) - address)
		return PTOS_EINVAL;
	/* Refresh whole host fields, then slice in guest big-endian order. This
	 * handles byte/word accesses and reads crossing two adjacent fields. */
	for (size_t i = 0; i < sizeof(live) / sizeof(live[0]); i++)
	{
		uint32_t base = live[i].address, n = live[i].width;
		if (address >= base + n || base >= address + width)
			continue;
		int32_t r = ptos_call(GEMDOS_OP_SSYSTEM, width_mode(n, 0), base, 0, 0);
		/* Every bit pattern is valid for the known 32-bit counters, including
		 * 0xffffffe0/-32 and 0xffffffdc/-36 just before wraparound. Narrow
		 * reads are zero-extended by pTOS, so negative results remain errors. */
		if (n < 4 && r < 0)
			return r;
		for (uint32_t j = 0; j < n; j++)
			low[base + j] = (uint32_t)r >> ((n - j - 1) * 8);
	}
	*value = 0;
	for (unsigned int i = 0; i < width; i++)
		*value = (*value << 8) | low[address + i];
	return 0;
}

int32_t ptos_low_write(uint32_t address, unsigned int width, uint32_t value)
{
	if ((width != 1 && width != 2 && width != 4) || address >= sizeof(low) || width > sizeof(low) - address)
		return PTOS_EINVAL;
	/* Refuse cross-field or partial host writes rather than modifying half
	 * a system variable or bypassing Ssystem's access restrictions. */
	for (size_t i = 0; i < sizeof(live) / sizeof(live[0]); i++)
	{
		uint32_t base = live[i].address, n = live[i].width;
		if (address >= base + n || base >= address + width)
			continue;
		if (address != base || width != n)
			return PTOS_EINVAL;
		int32_t r = ptos_call(GEMDOS_OP_SSYSTEM, width_mode(n, 1), base, value, 0);
		if (r < 0)
			return r;
	}
	for (unsigned int i = 0; i < width; i++)
		low[address + i] = value >> ((width - i - 1) * 8);
	return 0;
}

uint32_t ptos_read_memory_slow(uint32_t address, unsigned int width)
{
#ifdef PARATOS_NATIVE_AES
	if (ptos_aes_callback_stack_top) ptos_task_aes_check_sp();
	if (address < PTOS_ALLOC_START && address >= PTOS_SUPER_STACK_END - 7)
		ptos_task_aes_check_span(address, width);
#endif
	/* GEMBench drains the receive register and polls for transmitter ready.
	 * Present an idle IKBD. Normal input remains on the host's AES/BIOS path. */
	if (width == 1 && (address == IKBD_ACIA_STATUS || address == IKBD_ACIA_DATA) &&
		(m68k_get_reg(NULL, M68K_REG_SR) & 0x2000))
		return address == IKBD_ACIA_STATUS ? 2 : 0;
	uint32_t result = 0;
	if (address < sizeof(low) && width <= sizeof(low) - address)
	{
		if (ptos_low_read(address, width, &result) < 0)
			ptos_fault(address, "unsupported low-memory read");
		return result;
	}
	/* Byte assembly supports unaligned accesses on ARM as well as x32. */
	if (address > UINT32_MAX - (width - 1))
		ptos_fault(address, "wrapping guest read");
	for (unsigned int i = 0; i < width; i++)
	{
		uint32_t a = address + i;
		uint32_t byte;
		if (a < sizeof(low))
		{
			if (ptos_low_read(a, 1, &byte) < 0)
				ptos_fault(a, "unsupported low-memory read");
		}
		else
			byte = *(uint8_t *)ptos_guest_buffer(a, 1);
		result = (result << 8) | byte;
	}
	return result;
}

void ptos_write_memory_slow(uint32_t address, unsigned int width, uint32_t value)
{
#ifdef PARATOS_NATIVE_AES
	if (ptos_aes_callback_stack_top) ptos_task_aes_check_sp();
	if (address < PTOS_ALLOC_START && address >= PTOS_SUPER_STACK_END - 7)
		ptos_task_aes_check_span(address, width);
#endif
	if (width == 1 && address == IKBD_ACIA_DATA &&
		(m68k_get_reg(NULL, M68K_REG_SR) & 0x2000))
	{
		switch ((uint8_t)value)
		{
		case 0x08: /* Relative mouse mode */
		case 0x11: /* Resume output */
		case 0x12: /* Disable mouse */
		case 0x13: /* Pause output */
		case 0x14: /* Joystick event mode */
		case 0x1a: /* Disable joysticks */
			return;
		}
	}
	if (address < sizeof(low))
	{
		if (width > sizeof(low) - address || ptos_low_write(address, width, value) < 0)
			ptos_fault(address, "unsupported low-memory write");
		return;
	}
	uint8_t *p;
	p = ptos_guest_buffer(address, width);
	for (unsigned int i = 0; i < width; i++)
		p[i] = value >> ((width - i - 1) * 8);
}

/* Emit external definitions for callers of the memory interface. */
extern unsigned int m68k_read_memory_8(unsigned int address);
extern unsigned int m68k_read_memory_16(unsigned int address);
extern unsigned int m68k_read_memory_32(unsigned int address);
extern uint64_t m68k_read_memory_64(unsigned int address);
extern void m68k_write_memory_8(unsigned int address, unsigned int value);
extern void m68k_write_memory_16(unsigned int address, unsigned int value);
extern void m68k_write_memory_32(unsigned int address, unsigned int value);
extern void m68k_write_memory_64(unsigned int address, uint64_t value);

uint64_t ptos_read_memory_64_slow(uint32_t address)
{
	if (address > UINT32_MAX - 7) ptos_fault(address, "wrapping guest read");
	return ((uint64_t)ptos_read_memory_slow(address, 4) << 32) |
		ptos_read_memory_slow(address + 4, 4);
}

void ptos_write_memory_64_slow(uint32_t address, uint64_t value)
{
	if (address > UINT32_MAX - 7) ptos_fault(address, "wrapping guest write");
	ptos_write_memory_slow(address, 4, value >> 32);
	ptos_write_memory_slow(address + 4, 4, value);
}

unsigned int m68k_read_disassembler_8(unsigned int a) { return m68k_read_memory_8(a); }
unsigned int m68k_read_disassembler_16(unsigned int a) { return m68k_read_memory_16(a); }
unsigned int m68k_read_disassembler_32(unsigned int a) { return m68k_read_memory_32(a); }
