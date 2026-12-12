#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "host.h"

/* The same Musashi library serves pTOS builds with and without AES.
 * The linked runtime supplies the start of the directly mapped guest heap. */
extern const uint32_t ptos_direct_ram_start;
extern uint32_t ptos_aes_callback_stack_top;

unsigned int ptos_read_memory_16_slow(unsigned int address);

static inline __attribute__((always_inline))
unsigned int m68k_read_memory_16(unsigned int address)
{
	/* A callback can change A7 on any instruction. Its next fetch must
	 * reach the stack check, even when the code is in ordinary RAM. */
	if (address - PTOS_RAM_START <= PTOS_RAM_END - PTOS_RAM_START - 2 &&
		address >= ptos_direct_ram_start && !ptos_aes_callback_stack_top)
	{
		const uint8_t *bytes = (const uint8_t *)(uintptr_t)address;
		return ((unsigned int)bytes[0] << 8) | bytes[1];
	}
	return ptos_read_memory_16_slow(address);
}

unsigned int m68k_read_memory_8(unsigned int address);
unsigned int m68k_read_memory_32(unsigned int address);
uint64_t m68k_read_memory_64(unsigned int address);
void m68k_write_memory_8(unsigned int address, unsigned int value);
void m68k_write_memory_16(unsigned int address, unsigned int value);
void m68k_write_memory_32(unsigned int address, unsigned int value);
void m68k_write_memory_64(unsigned int address, uint64_t value);

int32_t ptos_memory_init(void);
void ptos_memory_destroy(void);
void ptos_memory_reset_low(void);
uint32_t ptos_guest_bytes(uint32_t address);
#ifdef PARATOS_NATIVE_AES
uint32_t ptos_guest_bytes_for(const void *owner, uint32_t address);
#endif
void *ptos_guest_buffer(uint32_t address, uint32_t length);
int ptos_guest_range(uint32_t address, uint32_t length);
const char *ptos_guest_string(uint32_t address, uint32_t limit);
int32_t ptos_low_read(uint32_t address, unsigned int width, uint32_t *value);
int32_t ptos_low_write(uint32_t address, unsigned int width, uint32_t value);
