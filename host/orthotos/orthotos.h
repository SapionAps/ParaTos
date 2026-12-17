#pragma once
#include <stddef.h>
#include <stdint.h>
#include <mint/cmpt.h>
#include "aes_prg.h"
#include "pexecve.h"
#include "virtual_entry.h"

enum { ORTHO_PAGE = 4096, ORTHO_TEXT = 0x7000, ORTHO_ENV_MAX = 32766 };
/* Private padding between the per-image trap entry and the clone stack. */
struct classic_client;
struct ortho_stage {
	volatile unsigned char launching;
	unsigned char manual;
	void *entry;
	void *top;
	cmpt_search_set searches;
	void *linea;
	int linea_fd;
	AES_PRG_LAUNCH aes;
	struct classic_client *aes_client;
	char command[PEXECVE_PATH_MAX];
	char tail[128];
	uint32_t virtual_vbr;
	struct {
		uint32_t vectors[0x103];
		uint32_t bounds[3], jar, cookies[6];
	} virtual_low;
};
static inline struct ortho_stage *ortho_stage(BASEPAGE *bp)
{
	return (struct ortho_stage *)(((uintptr_t)bp & ~(ORTHO_PAGE-1)) + ORTHO_STUB_BYTES);
}
_Static_assert(ORTHO_STUB_BYTES + sizeof(struct ortho_stage) + sizeof(BASEPAGE) + 768 <= ORTHO_PAGE,
	"space for the staged native entry stack");
long ortho_image(const char *path, uint32_t flags, int initial, BASEPAGE *parent,
	const char tail[128], const char *env, size_t env_size, BASEPAGE **output);
long ortho_absolute_path(const char *path, char destination[PEXECVE_PATH_MAX]);
long ortho_set_interpreter(const char *path);
void ortho_graphics_init(void);
long ortho_register_gem(BASEPAGE *bp);
int ortho_surface_fd(const char *environment, size_t bytes);
long ortho_register_linea(BASEPAGE *bp);
long ortho_register(BASEPAGE *bp);
void ortho_virtual_init(BASEPAGE *bp);
long __CDECL ortho_gem(uint32_t selector, void *block, BASEPAGE *bp);
void __CDECL orthotos_enter(BASEPAGE *bp, void *entry, void *top, int accessory) __attribute__((noreturn));
struct __attribute__((packed, aligned(2))) ortho_pexec_args {
	uint16_t mode;
	const char *path;
	void *tail;
	const char *env;
};
long ortho_pexec(BASEPAGE *bp, const struct ortho_pexec_args *args);
