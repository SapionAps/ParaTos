#include <stdint.h>
#include <mint/runtime_context.h>
#include "orthotos.h"
#include "tos_errors.h"

/* Psetunimpl enters on the PRG's user stack. Longwords in its GEMDOS
 * frame can start at any WORD boundary, including the Fselect masks. */
struct __attribute__((packed, aligned(2))) gemdos_frame {
	uint16_t opcode;
	union {
		_DTA *dta;
		struct ortho_pexec_args pexec;
		int32_t dir_handle;
		struct __attribute__((packed)) { const char *path; int16_t mode; } dir_open;
		struct __attribute__((packed)) {
			int16_t size;
			int32_t handle;
			void *name;
			XATTR *attr;
			long *status;
		} dir_read;
		struct { const char *path; int16_t attr; } first;
		struct { POLLFD *fds; uint32_t count; int32_t timeout; } poll;
		struct __attribute__((packed)) {
			uint16_t timeout;
			uint32_t *read, *write, *except;
		} select;
	} args;
};
_Static_assert(offsetof(struct gemdos_frame, args) == 2, "GEMDOS argument offset");
_Static_assert(offsetof(struct gemdos_frame, args.select.read) == 4, "Fselect mask offset");

_Static_assert(offsetof(struct gemdos_frame, args.dir_read.status) == 16, "Dxreaddir status offset");

long __CDECL ortho_gemdos(BASEPAGE *bp, const struct gemdos_frame *frame)
{
	switch (frame->opcode) {
	case 0x128:
		return cmpt_dopendir(frame->args.dir_open.path, frame->args.dir_open.mode);
	case 0x129:
		return cmpt_dreaddir(frame->args.dir_read.size, frame->args.dir_read.handle,
			frame->args.dir_read.name);
	case 0x12a:
		return cmpt_drewinddir(frame->args.dir_handle);
	case 0x12b:
		return cmpt_dclosedir(frame->args.dir_handle);
	case 0x142:
		return cmpt_dxreaddir(frame->args.dir_read.size, frame->args.dir_read.handle,
			frame->args.dir_read.name, frame->args.dir_read.attr, frame->args.dir_read.status);
	case 0x4b:
		return ortho_pexec(bp, &frame->args.pexec);
	/* Kernels with legacy descriptor entries handle these before Psetunimpl. */
	case 0x15a:
		return cmpt_fpoll(frame->args.poll.fds, frame->args.poll.count, frame->args.poll.timeout);
	case 0x11d:
		return cmpt_fselect(frame->args.select.timeout, frame->args.select.read,
			frame->args.select.write, frame->args.select.except);
	case 0x1a: case 0x2f: case 0x4e: case 0x4f:
		break;
	default:
		return TOS_EINVFN;
	}

	mint_runtime_context *ctx = mint_runtime_current(bp);
	cmpt_search_set *searches = ctx ? &ctx->searches : &ortho_stage(bp)->searches;
	if (ctx) bp = &ctx->base;
	switch (frame->opcode) {
	case 0x1a:
		cmpt_fsetdta(bp, frame->args.dta);
		return 0;
	case 0x2f:
		return (long)cmpt_fgetdta(bp);
	case 0x4e:
		return cmpt_dta_first(searches, cmpt_fgetdta(bp), frame->args.first.path,
			frame->args.first.attr);
	default: /* Fsnext */
		return cmpt_dta_next(searches, cmpt_fgetdta(bp));
	}
}
