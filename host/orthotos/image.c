#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <mint/osbind.h>
#include <mint/mintbind.h>
#include "orthotos.h"
#include "prg_image.h"
#include "mman.h"
#include "tos_errors.h"

enum { PAGE = ORTHO_PAGE, TPA_WORKSPACE = 256 * 1024, STAGED_TPA = 1024 * 1024 };
_Static_assert(sizeof(BASEPAGE) == 256, "classic 68k basepage layout");
extern const unsigned char ortho_stub[], ortho_stub_end[];

static int32_t read_exact(int32_t fd, void *buffer, uint32_t count)
{
	unsigned char *p = buffer;
	while (count) {
		long n = Fread(fd, count, p);
		if (n < 0) return n;
		if (!n || (uint32_t)n > count) return PRG_BAD_FORMAT;
		p += n;
		count -= n;
	}
	return 0;
}

static long map(uint32_t start, uint32_t bytes, int fd, uint32_t offset)
{
	return trap_1_wllllll(GEMDOS_MMAP, start, bytes, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | (start ? MAP_FIXED_NOREPLACE : 0) | (fd < 0 ? MAP_ANONYMOUS : 0), fd, offset);
}

static long populate(int fd, uint32_t text, const struct prg_image *image, uint32_t file_pages)
{
	uint32_t initialized = image->text + image->data;
	long rc;
	if (initialized > file_pages) {
		rc = Fseek(PRG_HEADER_SIZE + file_pages, fd, 0);
		if (rc < 0) return rc;
		rc = read_exact(fd, (void *)(text + file_pages), initialized - file_pages);
		if (rc < 0) return rc;
	}
	if (!image->absolute) {
		rc = Fseek(PRG_HEADER_SIZE + initialized + image->symbols, fd, 0);
		if (rc < 0) return rc;
		rc = prg_relocate((unsigned char *)text, initialized, text, fd, read_exact);
		if (rc < 0) return rc;
	}
	uint32_t code = image->text;
	int mixed = (code % PAGE) && (image->data || image->bss);
	if (mixed) code &= ~(PAGE - 1);
	if (code) {
		rc = trap_1_wlll(GEMDOS_MPROT, text, code, PROT_READ | PROT_EXEC);
		if (rc < 0) return rc;
	}
	return mixed ? trap_1_wlll(GEMDOS_MPROT, text + code, PAGE, PROT_M68K_TEXTDATA) : 0;
}

long ortho_image(const char *path, uint32_t flags, int initial, BASEPAGE *parent,
	const char tail[128], const char *env, size_t env_size, BASEPAGE **output)
{
	struct prg_image image = {0};
	char command[PEXECVE_PATH_MAX];
	int fd = -1;
	long rc;
	uint32_t start = 0, mapped = 0;
	char *environment = NULL;
	uint32_t env_pages = (env_size + PAGE - 1) & ~(PAGE - 1);
	int bound = 0;
	if (path) {
		rc = ortho_absolute_path(path, command);
		if (rc < 0) return rc;
		fd = Fopen(command, 0);
		if (fd < 0) return fd;
		unsigned char header[PRG_HEADER_SIZE];
		rc = read_exact(fd, header, sizeof(header));
		if (rc < 0) goto failed;
		rc = prg_decode(header, &image);
		if (rc < 0) goto failed;
		flags = image.flags;
		uint32_t reloc = PRG_HEADER_SIZE + image.text + image.data + image.symbols;
		rc = Fseek(0, fd, 2);
		if (rc < 0) goto failed;
		if ((uint32_t)rc < reloc || (!image.absolute && (uint32_t)rc - reloc < 4)) {
			rc = PRG_BAD_FORMAT; goto failed;
		}
	}
	uint32_t size = image.text + image.data + image.bss;
	if (size > INT32_MAX - TPA_WORKSPACE - 2 * PAGE - ORTHO_TEXT) { rc = TOS_ENSMEM; goto failed; }
	/* A classic CRT builds argv past BSS and carves its stack out of
	 * the TPA. The anonymous workspace is faulted in as the guest uses it. */
	uint32_t extent = PAGE + ((size + PAGE - 1) & ~(PAGE - 1)) + TPA_WORKSPACE;
	if (!initial && extent < STAGED_TPA) extent = STAGED_TPA;
	uint32_t file_pages = (image.text + image.data) & ~(PAGE - 1);
	/* Ask the VM for a gap large enough for every segment. Reacquire each
	 * run exclusively. A concurrent allocation can make staging fail safely. */
	start = ORTHO_TEXT - PAGE;
	if (!initial) {
		rc = map(0, extent + env_pages, -1, 0);
		if (rc < 0) goto failed;
		start = rc;
		rc = trap_1_wll(GEMDOS_MUNMAP, start + env_pages, extent);
		if (rc < 0) {
			trap_1_wll(GEMDOS_MUNMAP, start, extent + env_pages);
			goto failed;
		}
		environment = (char *)start;
		start += env_pages;
	}
	rc = map(start, PAGE, -1, 0);
	if (rc < 0) goto failed;
	mapped = PAGE;
	uint32_t text = start + PAGE;
	if (file_pages) {
		rc = map(text, file_pages, fd, PRG_HEADER_SIZE);
		if (rc < 0) goto failed;
		mapped += file_pages;
	}
	rc = map(start + mapped, extent - mapped, -1, 0);
	if (rc < 0) goto failed;
	mapped = extent;
	if (path) {
		rc = populate(fd, text, &image, file_pages);
		if (rc < 0) goto failed;
		rc = Fclose(fd);
		fd = -1;
		if (rc < 0) goto failed;
	}
	if (initial) {
		/* The running program inherits this environment for its lifetime.
		 * Only a staged environment is a separately freeable allocation. */
		rc = map(0, env_pages, -1, 0);
		if (rc < 0) goto failed;
		environment = (char *)rc;
	}
	memcpy(environment, env, env_size);
	BASEPAGE *bp = (BASEPAGE *)(text - sizeof(BASEPAGE));
	bp->p_lowtpa = (char *)bp;
	bp->p_hitpa = (char *)(start + extent);
	if (path) {
		bp->p_tbase = (char *)text;
		bp->p_tlen = image.text;
		bp->p_dbase = bp->p_tbase + image.text;
		bp->p_dlen = image.data;
		bp->p_bbase = bp->p_dbase + image.data;
		bp->p_blen = image.bss;
	}
	bp->p_reserved = (char *)flags; /* classic p_flags at offset 0x28 */
	bp->p_parent = parent;
	bp->p_env = environment;
	cmpt_fsetdta(bp, (_DTA *)bp->p_cmdlin);
	memcpy(bp->p_cmdlin, tail, 128);
	struct ortho_stage *stage = ortho_stage(bp);
	stage->manual = !path;
	if (path) strcpy(stage->command, command);
	memcpy(stage->tail, tail, sizeof(stage->tail));
	stage->aes = (AES_PRG_LAUNCH){stage->command, stage->tail, environment, env_size, 0};
	ortho_virtual_init(bp);
	memcpy((void *)start, ortho_stub, (uintptr_t)ortho_stub_end - (uintptr_t)ortho_stub);
	rc = trap_1_wlll(GEMDOS_MPROT, start, PAGE, PROT_M68K_TEXTDATA);
	if (rc < 0) goto failed;
	rc = trap_1_wlll(GEMDOS_MBINDALLOC, bp, start + extent - (uintptr_t)bp, 0);
	if (rc < 0) goto failed;
	bound = 1;
	if (!initial) {
		rc = trap_1_wlll(GEMDOS_MBINDALLOC, environment, env_size, bp);
		if (rc < 0) goto failed;
	}
	*output = bp;
	return 0;
failed:
	if (fd >= 0) Fclose(fd);
	if (environment) trap_1_wll(GEMDOS_MUNMAP, environment, env_pages);
	if (bound) Mfree((void *)(start + PAGE - sizeof(BASEPAGE)));
	else if (mapped) trap_1_wll(GEMDOS_MUNMAP, start, mapped);
	return rc;
}
