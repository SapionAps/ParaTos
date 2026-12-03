#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mint/basepage.h>
#include <mint/osbind.h>
#include <mint/mintbind.h>

#include "guest_launch.h"
#include "prg_image.h"
#include "startup.h"
#include "mman.h"

enum { PAGE = 4096, TEXT = 0x7000, STACK_SIZE = 65536 };
_Static_assert(sizeof(BASEPAGE) == 256, "classic 68k basepage layout");
extern void orthotos_enter(BASEPAGE *bp) __attribute__((noreturn));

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

static long map_at(uint32_t address, uint32_t bytes, int fd, uint32_t offset)
{
	long flags = MAP_FIXED_NOREPLACE | MAP_PRIVATE;
	if (fd < 0) flags |= MAP_ANONYMOUS;
	long result = trap_1_wllllll(GEMDOS_MMAP, address, bytes, PROT_READ | PROT_WRITE,
		flags, fd, offset);
	return result == (long)address ? 0 : result < 0 ? result : PRG_BAD_FORMAT;
}

/* This is the initial image in a fresh PROCESS. A failure returns to the ELF
 * CRT and process teardown releases every mapping, including partial images. */
static long load(int fd, BASEPAGE *bp)
{
	unsigned char header[PRG_HEADER_SIZE];
	struct prg_image image;
	long rc = read_exact(fd, header, sizeof(header));
	if (rc < 0) return rc;
	rc = prg_decode(header, &image);
	if (rc < 0) return rc;
	uint32_t initialized = image.text + image.data;
	uint32_t image_size = initialized + image.bss;
	if (image_size > INT32_MAX - TEXT - STACK_SIZE - PAGE) return PRG_BAD_FORMAT;
	uint32_t high = TEXT + ((image_size + PAGE - 1) & ~(PAGE - 1)) + STACK_SIZE;
	uint32_t file_pages = initialized & ~(PAGE - 1);
	uint32_t code_bytes = image.text;
	int mixed = (image.text & (PAGE - 1)) && (image.data || image.bss);
	if (mixed) code_bytes &= ~(PAGE - 1);
	long end = Fseek(0L, fd, 2);
	uint32_t reloc = PRG_HEADER_SIZE + initialized + image.symbols;
	if (end < 0) return end;
	if ((uint32_t)end < reloc || (!image.absolute && (uint32_t)end - reloc < 4))
		return PRG_BAD_FORMAT;

	rc = map_at(TEXT - PAGE, PAGE, -1, 0);
	if (rc < 0) return rc;
	if (file_pages) {
		rc = map_at(TEXT, file_pages, fd, PRG_HEADER_SIZE);
		if (rc < 0) return rc;
	}
	rc = map_at(TEXT + file_pages, high - TEXT - file_pages, -1, 0);
	if (rc < 0) return rc;
	if (initialized != file_pages) {
		rc = Fseek(PRG_HEADER_SIZE + file_pages, fd, 0);
		if (rc < 0) return rc;
		rc = read_exact(fd, (void *)(TEXT + file_pages), initialized - file_pages);
		if (rc < 0) return rc;
	}
	if (!image.absolute) {
		rc = Fseek(reloc, fd, 0);
		if (rc < 0) return rc;
		rc = prg_relocate((unsigned char *)TEXT, initialized, TEXT, fd, read_exact);
		if (rc < 0) return rc;
	}
	if (code_bytes) {
		rc = trap_1_wlll(GEMDOS_MPROT, TEXT, code_bytes, PROT_READ | PROT_EXEC);
		if (rc < 0) return rc;
	}
	if (mixed) {
		rc = trap_1_wlll(GEMDOS_MPROT, TEXT + code_bytes, PAGE, PROT_M68K_TEXTDATA);
		if (rc < 0) return rc;
	}
	bp->p_lowtpa = (char *)bp;
	bp->p_hitpa = (char *)high;
	bp->p_tbase = (char *)TEXT;
	bp->p_tlen = image.text;
	bp->p_dbase = (char *)(TEXT + image.text);
	bp->p_dlen = image.data;
	bp->p_bbase = (char *)(TEXT + initialized);
	bp->p_blen = image.bss;
	return 0;
}

int main(int argc, char **argv, char **envp)
{
	if (argc < 2) {
		fputs("Usage: ORTHOTOS.TOS program [arguments]\n", stderr);
		return 2;
	}
	const char *path = argv[1];
	char **guest = argv + 1;
	int count = argc - 1;
	char **last = envp;
	while (*last) last++;
	const uint32_t *aux = (const uint32_t *)(last + 1);
	for (; aux[0]; aux += 2) {
		if (aux[0] == DL_AT_PTOS_ENTRY_TYPE && aux[1] != PTOS_ENTRY_PROGRAM) {
			fputs("OrthoTOS: accessory startup is unavailable\n", stderr);
			return 1;
		}
		if (aux[0] == DL_AT_PTOS_LAUNCH_VECTORS) {
			const DL_LAUNCH_VECTORS *saved = (const void *)aux[1];
			char **original = (char **)saved->argv;
			int n = 0;
			while (original[n]) n++;
			/* binfmt inserted an interpreter prefix. A direct ELF launch
			 * can also carry a snapshot of its own unmodified vectors. */
			if (n < argc) {
				guest = original;
				envp = (char **)saved->envp;
				count = n;
			}
		}
	}
	BASEPAGE *bp = (BASEPAGE *)(TEXT - sizeof(BASEPAGE));
	int fd = Fopen(path, 0);
	long rc = fd;
	if (fd >= 0) {
		rc = load(fd, bp);
		long closed = Fclose(fd);
		if (!rc) rc = closed;
	}
	if (!rc) {
		bp->p_env = guest_build_environment(count, guest, guest[0], envp, 65536, NULL);
		if (!bp->p_env) rc = -39;
	}
	if (rc < 0) {
		fprintf(stderr, "OrthoTOS: %s: load failed (%ld)\n", path, rc);
		return 1;
	}
	bp->p_parent = _base->p_parent;
	bp->p_dta = bp->p_cmdlin;
	guest_command_tail(bp->p_cmdlin, count ? count - 1 : 0, count ? guest + 1 : guest);
	if (count) bp->p_cmdlin[0] = 127; /* The ARGV environment carries the original argv[0]. */
	Fsetdta(bp->p_dta);
	orthotos_enter(bp);
}
