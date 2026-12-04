#include <stdint.h>
#include <string.h>
#include <mint/runtime_context.h>
#include "orthotos.h"
#include "tos_errors.h"
#include "pexecve.h"

/* A TRAP #1 frame contains big-endian WORDs with two-byte alignment.
 * Copy only the arguments belonging to the selected opcode. */
long ortho_gemdos(BASEPAGE *bp, const uint16_t *frame)
{
	union {
		struct __attribute__((packed)) { const char *path; int16_t attr; } first;
		struct __attribute__((packed)) { uint16_t timeout; uint32_t *mask[3]; } select;
		struct { POLLFD *fds; uint32_t count; int32_t timeout; } poll;
		_DTA *dta;
	} args;
	unsigned int size;
	long rc;
	_DTA *dta;
	/* Pexec needs the real staged image. Only DTA compatibility uses the
	 * PROCESS-local selection and search filters inherited by a raw clone. */
	if (*frame == 0x4b) return ortho_pexec(bp, (const void *)(frame + 1));
	mint_runtime_context *ctx = mint_runtime_current(bp);
	cmpt_search_set *searches = ctx ? &ctx->searches : &ortho_stage(bp)->searches;
	if (ctx) bp = &ctx->base;
	switch (*frame) {
	case 0x2f: return (long)cmpt_fgetdta(bp);
	case 0x1a: size = sizeof(args.dta); break;
	case 0x4e: size = sizeof(args.first); break;
	case 0x4f: size = 0; break;
	case 0x11d: size = sizeof(args.select); break;
	case 0x15a: size = sizeof(args.poll); break;
	default: return TOS_EINVFN;
	}
	if (size) {
		if (Maccess(frame + 1, size, 1)) return TOS_EIMBA;
		memcpy(&args, frame + 1, size);
	}
	switch (*frame) {
	case 0x1a:
		if (Maccess(args.dta, sizeof(*args.dta), 0)) return TOS_EIMBA;
		cmpt_fsetdta(bp, args.dta);
		return 0;
	case 0x15a:
		return cmpt_fpoll(args.poll.fds, args.poll.count, args.poll.timeout);
	case 0x11d:
		for (int i = 0; i < 3; i++)
			if (args.select.mask[i] && Maccess(args.select.mask[i], sizeof(uint32_t), 0))
				return TOS_EIMBA;
		return cmpt_fselect(args.select.timeout, args.select.mask[0],
			args.select.mask[1], args.select.mask[2]);
	default:
		dta = cmpt_fgetdta(bp);
		if (Maccess(dta, sizeof(*dta), 0)) return TOS_EIMBA;
		if (*frame == 0x4f) return cmpt_dta_next(searches, dta);
		rc = ortho_string_bytes(args.first.path, PEXECVE_PATH_MAX, 0);
		if (rc < 0) return rc;
		return cmpt_dta_first(searches, dta, args.first.path, args.first.attr);
	}
}
