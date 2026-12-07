#pragma once
#include <stddef.h>
#include <stdint.h>
#include <mint/cmpt.h>
#include "aes_prg.h"
#include "pexecve.h"

enum { ORTHO_PAGE = 4096, ORTHO_TEXT = 0x7000, ORTHO_ENV_MAX = 32766 };
/* Private padding between the per-image trap entry and the clone stack. */
struct ortho_stage {
	volatile unsigned char launching;
	unsigned char manual;
	void *entry;
	void *top;
	cmpt_search_set searches;
	void *linea;
	int linea_fd;
	AES_PRG_LAUNCH aes;
	char command[PEXECVE_PATH_MAX];
	char tail[128];
};
static inline struct ortho_stage *ortho_stage(BASEPAGE *bp)
{
	return (struct ortho_stage *)(((uintptr_t)bp & ~(ORTHO_PAGE-1)) + 64);
}
long ortho_image(const char *path, uint32_t flags, int initial, BASEPAGE *parent,
	const char tail[128], const char *env, size_t env_size, BASEPAGE **output);
long ortho_absolute_path(const char *path, char destination[PEXECVE_PATH_MAX]);
long ortho_set_interpreter(const char *path);
void ortho_graphics_init(void);
long ortho_register_gem(BASEPAGE *bp);
int ortho_surface_fd(const char *environment, size_t bytes);
long ortho_register_linea(BASEPAGE *bp);
long ortho_register(BASEPAGE *bp);
void __CDECL orthotos_enter(BASEPAGE *bp, void *entry, void *top, int accessory) __attribute__((noreturn));
struct __attribute__((packed, aligned(2))) ortho_pexec_args {
	uint16_t mode;
	const char *path;
	void *tail;
	const char *env;
};
long ortho_pexec(BASEPAGE *bp, const struct ortho_pexec_args *args);
