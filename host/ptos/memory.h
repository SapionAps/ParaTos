#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "../../byteorder.h"
#include "host.h"

/* The same Musashi library serves pTOS builds with and without AES.
 * The linked runtime supplies the start of the directly mapped guest heap. */
extern const uint32_t ptos_direct_ram_start;
extern uint32_t ptos_aes_callback_stack_top;

uint32_t ptos_read_memory_slow(uint32_t address, unsigned int width);
uint64_t ptos_read_memory_64_slow(uint32_t address);
void ptos_write_memory_slow(uint32_t address, unsigned int width, uint32_t value);
void ptos_write_memory_64_slow(uint32_t address, uint64_t value);

/* Accesses during AES callbacks must reach the stack-pointer check, even
 * when the address is in the directly mapped guest heap. */
#define PTOS_DIRECT_RAM_ACCESS(address, width) \
	((address) - PTOS_RAM_START <= PTOS_RAM_END - PTOS_RAM_START - (width) && \
	 (address) >= ptos_direct_ram_start && !ptos_aes_callback_stack_top)

inline __attribute__((always_inline))
unsigned int m68k_read_memory_8(unsigned int address)
{
	if (PTOS_DIRECT_RAM_ACCESS(address, 1))
		return *(const uint8_t *)(uintptr_t)address;
	return ptos_read_memory_slow(address, 1);
}

/* Fixed-size copies allow unaligned accesses without violating aliasing. */
inline __attribute__((always_inline))
unsigned int m68k_read_memory_16(unsigned int address)
{
	if (!PTOS_DIRECT_RAM_ACCESS(address, 2))
		return ptos_read_memory_slow(address, 2);
	uint16_t value;
	__builtin_memcpy(&value, (const void *)(uintptr_t)address, sizeof(value));
	return paratos_be16toh(value);
}

inline __attribute__((always_inline))
unsigned int m68k_read_memory_32(unsigned int address)
{
	if (!PTOS_DIRECT_RAM_ACCESS(address, 4))
		return ptos_read_memory_slow(address, 4);
	uint32_t value;
	__builtin_memcpy(&value, (const void *)(uintptr_t)address, sizeof(value));
	return paratos_be32toh(value);
}

inline __attribute__((always_inline))
uint64_t m68k_read_memory_64(unsigned int address)
{
	if (!PTOS_DIRECT_RAM_ACCESS(address, 8))
		return ptos_read_memory_64_slow(address);
	uint64_t value;
	__builtin_memcpy(&value, (const void *)(uintptr_t)address, sizeof(value));
	return paratos_be64toh(value);
}

inline __attribute__((always_inline))
void m68k_write_memory_8(unsigned int address, unsigned int value)
{
	if (PTOS_DIRECT_RAM_ACCESS(address, 1))
		*(uint8_t *)(uintptr_t)address = (uint8_t)value;
	else
		ptos_write_memory_slow(address, 1, value);
}

inline __attribute__((always_inline))
void m68k_write_memory_16(unsigned int address, unsigned int value)
{
	if (PTOS_DIRECT_RAM_ACCESS(address, 2))
	{
		const uint16_t encoded = paratos_htobe16(value);
		__builtin_memcpy((void *)(uintptr_t)address, &encoded, sizeof(encoded));
	}
	else
		ptos_write_memory_slow(address, 2, value);
}

inline __attribute__((always_inline))
void m68k_write_memory_32(unsigned int address, unsigned int value)
{
	if (PTOS_DIRECT_RAM_ACCESS(address, 4))
	{
		const uint32_t encoded = paratos_htobe32(value);
		__builtin_memcpy((void *)(uintptr_t)address, &encoded, sizeof(encoded));
	}
	else
		ptos_write_memory_slow(address, 4, value);
}

inline __attribute__((always_inline))
void m68k_write_memory_64(unsigned int address, uint64_t value)
{
	if (PTOS_DIRECT_RAM_ACCESS(address, 8))
	{
		const uint64_t encoded = paratos_htobe64(value);
		__builtin_memcpy((void *)(uintptr_t)address, &encoded, sizeof(encoded));
	}
	else
		ptos_write_memory_64_slow(address, value);
}

#undef PTOS_DIRECT_RAM_ACCESS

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
