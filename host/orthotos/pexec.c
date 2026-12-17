#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mint/osbind.h>
#include <mint/mintbind.h>
#include "orthotos.h"
#include <mint/runtime_context.h>
#include "guest_exec.h"
#include "guest_launch.h"
#include "tos_errors.h"
#include "pexecve.h"
#include "psetunimpl.h"
#include "mman.h"
#include "pclone.h"

static char interpreter[PEXECVE_PATH_MAX];
extern const unsigned char ortho_stub[], ortho_stub_end[];
extern const unsigned char ortho_virtual_stub[];
extern void ortho_xbios_trap(void);

long ortho_absolute_path(const char *path, char destination[PEXECVE_PATH_MAX])
{
	if (!path || !*path) return TOS_EINVAL;
	int drive = Dgetdrv();
	if (path[1] == ':') {
		drive = ((unsigned char)path[0] & ~32) - 'A';
		path += 2;
	}
	if (drive < 0 || drive >= 26 || !*path) return TOS_EINVAL;
	char cwd[PEXECVE_PATH_MAX] = "";
	if (*path == '/' || *path == '\\') path++;
	else {
		long rc = Dgetcwd(cwd, drive + 1, sizeof(cwd));
		if (rc < 0) return rc;
	}
	char *directory = cwd + (*cwd == '/' || *cwd == '\\');
	int n = snprintf(destination, PEXECVE_PATH_MAX, "%c:\\%s%s%s", 'A'+drive,
		directory, *directory ? "\\" : "", path);
	if (n < 0 || (size_t)n >= PEXECVE_PATH_MAX) return TOS_EBADARG;
	for (char *p = destination; *p; ++p) if (*p == '/') *p = '\\';
	return 0;
}

long ortho_set_interpreter(const char *path)
{
	return ortho_absolute_path(path, interpreter);
}

long ortho_register(BASEPAGE *bp)
{
	long rc = mint_runtime_bind(bp);
	if (rc < 0) return rc;
	rc = (long)Psetunimpl(1, (ptos_trap_handler)((uintptr_t)bp & ~(ORTHO_PAGE-1)));
	if (rc < 0) return rc;
	rc = (long)Psetunimpl(14, ortho_xbios_trap);
	if (rc < 0) return rc;
	uintptr_t page = (uintptr_t)bp & ~(ORTHO_PAGE - 1);
	rc = (long)Psetunimpl(PTOS_TRAP_VIRTUAL_SUPER,
		(ptos_trap_handler)(page + ((uintptr_t)ortho_virtual_stub - (uintptr_t)ortho_stub)));
	if (rc < 0 && rc != TOS_EINVAL) return rc;
	rc = ortho_register_gem(bp);
	return rc < 0 ? rc : ortho_register_linea(bp);
}

static int32_t execute(uint16_t mode, const char *path, char *const argv[], char *const envp[])
{
	return trap_1_wwlll(GEMDOS_PEXECVE, mode, path, argv, envp);
}

static int32_t is_prg(const char *path)
{
	long fd = Fopen(path, 0);
	if (fd < 0) return fd;
	unsigned char magic[2];
	long n = Fread(fd, sizeof(magic), magic);
	long rc = Fclose(fd);
	if (n < 0) return n;
	if (rc < 0) return rc;
	return n == 2 && magic[0] == 0x60 && magic[1] == 0x1a;
}

static void __CDECL start(void *argument)
{
	BASEPAGE *bp = argument;
	if (ortho_register(bp) < 0) Pterm(1);
	/* A reusable staged TPA starts with fresh directory ownership. */
	memset(&ortho_stage(bp)->searches, 0, sizeof(cmpt_search_set));
	ortho_stage(bp)->aes_client = NULL;
	cmpt_fsetdta(bp, (_DTA *)bp->p_cmdlin);
	orthotos_enter(bp, ortho_stage(bp)->entry, ortho_stage(bp)->top, 0);
}

static long go(BASEPAGE *parent, BASEPAGE *bp, int consume, int async)
{
	uintptr_t base = (uintptr_t)bp, page = base & ~(ORTHO_PAGE - 1);
	if ((base & (ORTHO_PAGE - 1)) != ORTHO_PAGE - sizeof(*bp) || bp == parent)
		return TOS_EIMBA;
	long size = trap_1_wlll(GEMDOS_MBINDALLOC, base, MBLOCK_IDLE_SIZE, 0);
	if (size < 0) return size;
	if ((size_t)size < sizeof(*bp) + 0x28 ||
		bp->p_lowtpa != (char *)bp || bp->p_parent != parent ||
		memcmp((const void *)page, ortho_stub, (uintptr_t)ortho_stub_end - (uintptr_t)ortho_stub))
		return TOS_EIMBA;
	uintptr_t entry = (uintptr_t)bp->p_tbase, end = base + size;
	struct ortho_stage *stage = ortho_stage(bp);
	int in_tpa = entry >= base + sizeof(*bp) && entry < end;
	if (entry & 1) return TOS_EINVAL;
	/* MiNT tfork sets p_tbase to a routine in the caller, with no
	 * text segment. The child shares that address space in 4/104. */
	if (in_tpa) {
		if (bp->p_tlen < 0 || (uint32_t)bp->p_tlen > end - entry ||
			(bp->p_tlen && Maccess((void *)entry, bp->p_tlen, 1))) return TOS_EIMBA;
	} else if (!stage->manual || consume || bp->p_tlen ||
		entry < PTOS_MMAP_FIXED_MIN || Maccess((void *)entry, sizeof(uint16_t), 1)) {
		return TOS_EIMBA;
	}
	char *original_top = bp->p_hitpa;
	uintptr_t top = (uintptr_t)original_top;
	if (top > end) top = end;
	if (top < base + sizeof(*bp) + 0x28 || (top & 1) ||
		Maccess((void *)(top - 0x28), 0x28, 0)) return TOS_EIMBA;
	const char *env = stage->aes.environment;
	long env_size = trap_1_wlll(GEMDOS_MBINDALLOC, env, MBLOCK_IDLE_SIZE, base);
	if (env_size < 2 || env != bp->p_env ||
		((uintptr_t)env + env_size + ORTHO_PAGE - 1) / ORTHO_PAGE != page / ORTHO_PAGE)
		return TOS_EIMBA;
	if (__atomic_test_and_set(&stage->launching, __ATOMIC_ACQUIRE)) return TOS_EACCDN;
	long rc = trap_1_wlll(GEMDOS_MBINDALLOC, base, MBLOCK_IDLE_SIZE, 0);
	if (rc < 0) goto unlock;
	if (stage->manual && in_tpa && bp->p_tlen) {
		uintptr_t code_page = entry & ~(ORTHO_PAGE - 1);
		uintptr_t code_end = entry + bp->p_tlen;
		/* Hand-built TPAs can still have writable bytes on either side
		 * of TEXT. Use the explicit m68k selector only on boundary pages. */
		while (code_page < code_end) {
			long protection = code_page < entry || code_end - code_page < ORTHO_PAGE ?
				PROT_M68K_TEXTDATA : PROT_READ | PROT_EXEC;
			rc = trap_1_wlll(GEMDOS_MPROT, code_page, ORTHO_PAGE, protection);
			if (rc < 0) goto unlock;
			code_page += ORTHO_PAGE;
		}
	}
	/* The startup stack grows into the padding above the image state. Its
	 * clone lease spans the last page of the separate environment and the
	 * first page of the image, so neither block can be freed during entry. */
	stage->entry = (void *)entry;
	stage->top = (void *)top;
	stage->linea_fd = ortho_surface_fd(env, env_size);
	memcpy(stage->tail, bp->p_cmdlin, sizeof(stage->tail));
	bp->p_hitpa = (char *)top;
	int32_t pid = 0;
	struct {
		struct ptos_clone_args clone;
		struct ptos_clone_blocks blocks;
	} request = {
		.clone = {
			.flags = (consume ? CLONE_PRIVATE_PID | CLONE_MOVE_BLOCKS : CLONE_VM) |
				CLONE_COPY_ALL_HANDLES | CLONE_CLOSE_ON_EXEC | CLONE_COPY_CWD,
			.entry = start, .argument = bp, .stack_base = (void *)(page - 16),
			.stack_size = ORTHO_PAGE - sizeof(*bp) + 16,
			.child_pid = consume ? NULL : &pid
		},
		.blocks = { base, (uintptr_t)env }
	};
	rc = trap_1_wll(GEMDOS_PCLONE, &request, consume ? sizeof(request) : sizeof(request.clone));
	if (rc < 0) {
		bp->p_hitpa = original_top;
		goto unlock;
	}
	if (consume) pid = rc; /* both source blocks were consumed at publication */
	else __atomic_clear(&stage->launching, __ATOMIC_RELEASE);
	return async ? pid : Pwaitpid(pid, PTOS_WAIT_EXIT_WORD, NULL);
unlock:
	__atomic_clear(&stage->launching, __ATOMIC_RELEASE);
	return rc;
}

static long environment_bytes(const char *env)
{
	if (!env) return TOS_EIMBA;
	for (size_t i = 1; i < ORTHO_ENV_MAX; i++) {
		if (!env[i - 1] && !env[i]) return i + 1;
	}
	return TOS_EBADARG;
}

long ortho_pexec(BASEPAGE *current, const struct ortho_pexec_args *args)
{
	uint16_t mode = args->mode;
	if (mode & 0x8000) return TOS_EINVFN;
	int consume, async;
	if (guest_go_mode(mode, &consume, &async)) return go(current, args->tail, consume, async);
	int stage = mode == 3 || mode == 5 || mode == 7;
	if (!stage && mode != 0 && mode != 100 && mode != 200) return TOS_EINVFN;
	static const char empty_tail[128];
	const char *tail = args->tail ? args->tail : empty_tail;
	if ((unsigned char)tail[0] > 127) return TOS_EBADARG;
	const char *env = args->env ? args->env : current->p_env;
	long n = environment_bytes(env);
	if (n < 0) return n;
	const char *path = NULL;
	if (mode != 5 && mode != 7) {
		path = args->path;
		if (!path) return TOS_EIMBA;
		if (strnlen(path, PEXECVE_PATH_MAX) == PEXECVE_PATH_MAX) return TOS_EBADARG;
	}
	if (stage) {
		BASEPAGE *bp;
		long rc = ortho_image(path, mode == 7 ? (uintptr_t)args->path : 0,
			0, current, tail, env, n, &bp);
		return rc < 0 ? rc : (long)bp;
	}
	return guest_exec_path(mode, interpreter, path, tail, env, n, args->env != NULL, is_prg, execute);
}
