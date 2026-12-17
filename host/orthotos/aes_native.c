#define AES_LEGACY_API
#include "libaes.h"
#include "libaes_classic.h"
#include "libvdi_display.h"
#include "dlfcn.h"
#include <string.h>

#include "aes_native.h"

struct ortho_aes_api ortho_aes_api;

int ortho_aes_load(void *handle, int32_t (*metrics)(VDI_DISPLAY_METRICS *))
{
	struct ortho_aes_api resolved;
	if (!handle || !metrics) return 0;
#define RESOLVE(name) do { \
	void *symbol = dlsym(handle, #name); \
	if (!ptos_dlvalidate(handle, #name, symbol, 1, PTOS_DL_FUNCTION)) return 0; \
	resolved.name = (__typeof__(resolved.name))symbol; \
} while (0);
	ORTHO_AES_SYMBOLS(RESOLVE)
#undef RESOLVE
	resolved.vdi_display_metrics = metrics;
	ortho_aes_api = resolved;
	return 1;
}

int ortho_aes_available(void)
{
	return ortho_aes_api.mt_appl_init_68k != NULL;
}

int ortho_aes_access(uint32_t address, uint32_t length, int write)
{
	return address && length && length <= INT32_MAX && length <= UINT32_MAX - address &&
	       Maccess((const void *)(uintptr_t)address, length, write ? 0 : 1) == 0;
}

void *ortho_aes_allocate(size_t bytes)
{
	/* A staged PRG can share the parent's libc data. Each allocation must
	 * belong to this process even when it leaves without appl_exit. */
	if (!bytes || bytes > INT32_MAX) return NULL;
	long address = (long)Malloc(bytes);
	if (address <= 0) return NULL;
	void *pointer = (void *)(uintptr_t)address;
	memset(pointer, 0, bytes);
	return pointer;
}

void ortho_aes_free(void *pointer)
{
	if (pointer) Mfree(pointer);
}
