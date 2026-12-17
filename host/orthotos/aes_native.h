#pragma once

#include <mint/mintbind.h>
#include "aes_loader.h"
#include "mman.h"
#include "threadcalls.h"
#include "aes_symbols.h"
#include "../ptos/host.h"

int ortho_aes_available(void);
int ortho_aes_access(uint32_t address, uint32_t length, int write);
void *ortho_aes_allocate(size_t bytes);
void ortho_aes_free(void *pointer);

struct ortho_aes_api {
#define DECLARE(name) __typeof__(&name) name;
	ORTHO_AES_SYMBOLS(DECLARE)
	DECLARE(vdi_display_metrics)
#undef DECLARE
};
extern struct ortho_aes_api ortho_aes_api;

#define AES(name) ortho_aes_api.name
#define classic_new(bytes) ortho_aes_allocate(bytes)
#define classic_delete(pointer) ortho_aes_free(pointer)
#define classic_open(path) Fopen(path, 0)
#define classic_seek(fd, offset, mode) Fseek(offset, fd, mode)
#define classic_read(fd, address, bytes) Fread(fd, bytes, (void *)(uintptr_t)(address))
#define classic_close(fd) Fclose(fd)
#define CLASSIC_RESOURCE_LIMIT (INT32_MAX / 2u)

static inline int ptos_guest_range(uint32_t address, uint32_t length)
{
	return ortho_aes_access(address, length, 0);
}

static inline int writable(uint32_t address, uint32_t length)
{
	return ortho_aes_access(address, length, 1);
}

static inline uint64_t ptos_allocation_id(uint32_t address, uint32_t length)
{
	uint32_t request[3] = {length, 0, 0};
	if (trap_1_wlll(GEMDOS_MBINDALLOC, address, MBLOCK_IDENTITY, request) != 0)
		return 0;
	return (uint64_t)request[1] << 32 | request[2];
}

static inline int32_t ptos_alloc(uint32_t bytes)
{
	return (intptr_t)ortho_aes_allocate(bytes);
}

static inline int32_t ptos_free(uint32_t address)
{
	return Mfree((void *)(uintptr_t)address);
}

static inline int m68k_read_memory_8(uint32_t address)
{
	return *(const uint8_t *)(uintptr_t)address;
}

static inline uint16_t m68k_read_memory_16(uint32_t address)
{
	uint16_t value;
	__builtin_memcpy(&value, (const void *)(uintptr_t)address, sizeof(value));
	return value;
}

static inline uint32_t m68k_read_memory_32(uint32_t address)
{
	uint32_t value;
	__builtin_memcpy(&value, (const void *)(uintptr_t)address, sizeof(value));
	return value;
}

static inline void m68k_write_memory_8(uint32_t address, uint8_t value)
{
	if (writable(address, sizeof(value)))
		*(uint8_t *)(uintptr_t)address = value;
}

static inline void m68k_write_memory_16(uint32_t address, uint16_t value)
{
	if (writable(address, sizeof(value)))
		__builtin_memcpy((void *)(uintptr_t)address, &value, sizeof(value));
}

static inline void m68k_write_memory_32(uint32_t address, uint32_t value)
{
	if (writable(address, sizeof(value)))
		__builtin_memcpy((void *)(uintptr_t)address, &value, sizeof(value));
}
