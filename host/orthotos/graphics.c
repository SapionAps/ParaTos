/* Native GEM calls run in the PRG's address space using its original arrays. */
#include <stdint.h>
#include <mint/mintbind.h>
#include <mt_gem.h>
#include <string.h>
#include "orthotos.h"
#include "psetunimpl.h"
#include "vdi_linea.h"

#include "file_image.h"
#include "libdir.h"
#include "tos_errors.h"

typedef void (*vdi_entry)(VDIPB *pb);
static vdi_entry native_vdi;
static vdi_linea_fn native_linea;
extern const unsigned char ortho_stub[], ortho_linea_stub[], ortho_linea_entries[];

static uint32_t function(const DL_FILE_IMAGE *image, const char *name)
{
	DL_SYMBOL symbol;
	uint32_t address;
	return dl_find_symbol(&image->object, name, &symbol, &address) == DL_OK &&
	       (symbol.info & 15) == 2 && dl_file_code(image, address) ? address : 0;
}


/* Invoked once by the enclosing ELF at startup, before any PRG threads run.
 * A missing graphics installation must still allow text programs to start. */
void ortho_graphics_init(void)
{
#ifdef __FASTCALL__
	const char soname[] = "libvdif.so";
	char path[] = "A:" DL_LIBDIR "libvdif.so";
#else
	const char soname[] = "libvdi.so";
	char path[] = "A:" DL_LIBDIR "libvdi.so";
#endif
	DL_FILE_IMAGE image;
	long drive = Ssystem(11, 0x446, 0);
	if (drive < 0 || drive >= 26) return;
	path[0] += drive;
	if (dl_file_open_standalone(&image, path, soname) != DL_OK) return;
	native_vdi = (vdi_entry)(uintptr_t)function(&image, "vdi");
	native_linea = (vdi_linea_fn)(uintptr_t)function(&image, "vdi_linea");
	if (!native_vdi && !native_linea) dl_file_close(&image);
}

static int range(const void *p, uint32_t bytes, short mode)
{
	return !bytes || (p && !((uintptr_t)p & 1) && bytes <= INT32_MAX &&
		Maccess(p, bytes, mode) == 0);
}

static int valid_bitmap(VDIPB *pb)
{
	MFDB *form;
	if (!range(pb->control + 7, sizeof(form), 1)) return 0;
	__builtin_memcpy(&form, pb->control + 7, sizeof(form));
	if (!range(form, sizeof(*form), 0)) return 0;
	if (!form->fd_addr) return 1;
	if (form->fd_wdwidth <= 0 || form->fd_h <= 0 || form->fd_nplanes != 32)
		return 0;
	uint32_t stride = (uint32_t)form->fd_wdwidth * 64;
	return (uint32_t)form->fd_h <= INT32_MAX / stride &&
		Maccess(form->fd_addr, stride * form->fd_h, 0) == 0;
}

static int valid_vdi(VDIPB *pb)
{
	if (!range(pb, sizeof(*pb), 1) || !range(pb->control, 7 * sizeof(short), 0))
		return 0;
	const short *c = pb->control;
	if (c[1] < 0 || c[3] < 0 || !range(pb->ptsin, (unsigned)c[1] * 4, 1) ||
	    !range(pb->intin, (unsigned)c[3] * 2, 1)) return 0;
	if (c[0] == 1 || c[0] == 100 || c[0] == 102) {
		if (!range(pb->intout, 45 * sizeof(short), 0) ||
		    !range(pb->ptsout, 12 * sizeof(short), 0)) return 0;
		return c[0] != 100 || c[5] != 1 || valid_bitmap(pb);
	}
	return (!pb->intout || range(pb->intout, sizeof(short), 0)) &&
	       (!pb->ptsout || range(pb->ptsout, 2 * sizeof(short), 0));
}

long __CDECL ortho_gem(uint32_t selector, void *block)
{
	switch (selector) {
	case 115:
		if (!native_vdi) return -1;
		if (!valid_vdi(block)) return TOS_EIMBA;
		native_vdi(block);
		return 0;
	case 200: /* Native libaes support is tracked by pTOS #898. */
	default:
		return -1;
	}
}

/* A launcher can delegate a window backing descriptor. Stop at ARGV=,
 * beyond which the classic environment contains command arguments. */
int ortho_surface_fd(const char *p, size_t bytes)
{
	static const char name[] = "PTOS_VDI_SURFACE=";
	while (bytes && *p) {
		size_t n = strnlen(p, bytes);
		if (n == bytes || (n >= 5 && !memcmp(p, "ARGV=", 5))) break;
		if (n >= sizeof(name) && !memcmp(p, name, sizeof(name)-1)) {
			int fd = 0;
			for (size_t i = sizeof(name)-1; i < n; ++i) {
				if (p[i] < '0' || p[i] > '9') return -1;
				fd = fd * 10 + p[i] - '0';
				if (fd > INT16_MAX) return -1;
			}
			return fd;
		}
		p += n + 1; bytes -= n + 1;
	}
	return -1;
}

void __CDECL ortho_linea(BASEPAGE *bp, struct vdi_linea_regs *regs, unsigned int opcode)
{
	struct ortho_stage *stage = ortho_stage(bp);
	native_linea(&stage->linea, stage->linea_fd, opcode, regs, ortho_linea_entries);
}

long ortho_register_linea(BASEPAGE *bp)
{
	if (!native_linea) return 0;
	struct ortho_stage *stage = ortho_stage(bp);
	stage->linea = NULL;
	if (stage->linea_fd >= 0) {
		/* Bind at process entry, before an application can close or reuse
		 * the delegated descriptor. A bad descriptor grants no target. */
		struct vdi_linea_regs regs = {0};
		ortho_linea(bp, &regs, 0xa000);
		if (!stage->linea) stage->linea_fd = -1;
	}
	uintptr_t page = (uintptr_t)bp & ~(ORTHO_PAGE-1);
	long rc = (long)Psetunimpl(PTOS_LINE_A_FIRST,
		(ptos_trap_handler)(page + ((uintptr_t)ortho_linea_stub - (uintptr_t)ortho_stub)));
	return rc < 0 ? rc : 0;
}
