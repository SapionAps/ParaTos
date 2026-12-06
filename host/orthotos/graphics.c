/* Native GEM calls run in the PRG's address space using its original arrays. */
#include <stdint.h>
#include <mint/mintbind.h>
#include <mt_gem.h>

#include "file_image.h"
#include "libdir.h"
#include "tos_errors.h"

typedef void (*vdi_entry)(VDIPB *pb);
static vdi_entry native_vdi;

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
	DL_SYMBOL symbol;
	uint32_t address;
	long drive = Ssystem(11, 0x446, 0);
	if (drive < 0 || drive >= 26) return;
	path[0] += drive;
	if (dl_file_open_standalone(&image, path, soname) != DL_OK) return;
	if (dl_find_symbol(&image.object, "vdi", &symbol, &address) == DL_OK &&
	    (symbol.info & 15) == 2 && dl_file_code(&image, address)) {
		native_vdi = (vdi_entry)(uintptr_t)address;
		return; /* the ELF owns the mapping until exec or address-space exit */
	}
	dl_file_close(&image);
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
