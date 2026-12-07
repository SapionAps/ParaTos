/* Native GEM calls run in the PRG's address space using its original arrays. */
#include <stdint.h>
#include <mint/mintbind.h>
#include <mt_gem.h>
#include <string.h>
#include "orthotos.h"
#include "mman.h"
#include "psetunimpl.h"
#include "user_callback.h"
#include "vdi_linea.h"

#include "dlfcn.h"
#include "tos_errors.h"

typedef void (*vdi_entry)(VDIPB *pb);
typedef long (*aes_entry)(AESPB *pb, const AES_PRG_LAUNCH *launch);
static aes_entry native_aes;
static vdi_entry native_vdi;
static int32_t (*native_gdos)(void);
static vdi_linea_fn native_linea;
extern const unsigned char ortho_stub[], ortho_gem_stub[], ortho_linea_stub[], ortho_linea_entries[];

static void *function(void *handle, const char *name)
{
	void *address = dlsym(handle, name);
	return ptos_dlvalidate(handle, name, address, 1, PTOS_DL_FUNCTION) ? address : NULL;
}

/* Graphics are optional. A successful handle stays open for the enclosing
 * ELF process, across staged PRGs that retain the registered entry points. */
void ortho_graphics_init(void)
{
#ifdef __FASTCALL__
	const char vdi_name[] = "libvdif.so", aes_name[] = "libaesf.so";
#else
	const char vdi_name[] = "libvdi.so", aes_name[] = "libaes.so";
#endif
	void *handle = dlopen(vdi_name, RTLD_NOW | RTLD_LOCAL);
	if (handle) {
		native_vdi = (vdi_entry)function(handle, "vdi");
		native_gdos = native_vdi ? (int32_t (*)(void))function(handle, "vdi_gdos") : NULL;
		native_linea = (vdi_linea_fn)function(handle, "vdi_linea");
		if (!native_vdi && !native_linea) dlclose(handle);
	}
	handle = dlopen(aes_name, RTLD_NOW | RTLD_LOCAL);
	if (handle) {
		native_aes = (aes_entry)function(handle, "aes_prg");
		if (!native_aes) dlclose(handle);
	}
}

static ptos_trap_handler image_trap(BASEPAGE *bp, const unsigned char *entry)
{
	uintptr_t page = (uintptr_t)bp & ~(ORTHO_PAGE-1);
	return (ptos_trap_handler)(page + ((uintptr_t)entry - (uintptr_t)ortho_stub));
}

long ortho_register_gem(BASEPAGE *bp)
{
	long rc = (long)Psetunimpl(2, image_trap(bp, ortho_gem_stub));
#ifdef USER_CALLBACK_M68K_SELECTOR
	/* A PRG runs on its TPA stack, outside the ELF launcher's tracked
	 * stack. Give typed vectors a scoped stack so it is reclaimed after
	 * exit even when a staged launch shares the parent's address space. */
	USER_CALLBACK_STACK stack;

	if (rc < 0 || !native_vdi) return rc < 0 ? rc : 0;
	rc = Psigaltstack(NULL, &stack);
	if (rc == TOS_EINVFN) return 0;
	if (rc < 0 || !(stack.ss_flags & USER_CALLBACK_SS_DISABLE)) return rc;
	long address = trap_1_wllllll(GEMDOS_MMAP, 0, USER_CALLBACK_MIN_STACK,
		PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_SCOPED, -1, 0);
	if (address <= 0) return address < 0 ? address : TOS_ENSMEM;
	stack = (USER_CALLBACK_STACK){(uintptr_t)address, USER_CALLBACK_MIN_STACK, 0};
	rc = Psigaltstack(&stack, NULL);
	if (rc < 0) trap_1_wll(GEMDOS_MUNMAP, address, USER_CALLBACK_MIN_STACK);
#endif
	return rc < 0 ? rc : 0;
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
	if (c[0] == 130 && pb->intout)
		return range(pb->intout, (c[5] == 1 ? 35 : 34) * sizeof(short), 0);
	return (!pb->intout || range(pb->intout, sizeof(short), 0)) &&
	       (!pb->ptsout || range(pb->ptsout, 2 * sizeof(short), 0));
}

long __CDECL ortho_gem(uint32_t selector, void *block, BASEPAGE *bp)
{
	switch ((uint16_t)selector) {
	case 0xfffe: /* vq_gdos */
		return native_gdos ? native_gdos() : -2;
	case 115:
		if (!native_vdi) return -1;
		if (!valid_vdi(block)) return TOS_EIMBA;
		native_vdi(block);
		return 0;
	case 200:
		return native_aes ? native_aes(block, &ortho_stage(bp)->aes) : -1;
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
	if (!stage->linea) {
		regs->d0 = TOS_EUNDEV;
		return;
	}
	native_linea(&stage->linea, -1, opcode, regs, ortho_linea_entries);
}

long ortho_register_linea(BASEPAGE *bp)
{
	if (!native_linea) return 0;
	struct ortho_stage *stage = ortho_stage(bp);
	stage->linea = NULL;
	/* Publish the table before the handler can be inherited. It belongs
	 * to this staged process even if its first A000 runs in a VM peer. */
	struct vdi_linea_regs regs = {0};
	native_linea(&stage->linea, stage->linea_fd, 0xa000, &regs, ortho_linea_entries);
	if (!stage->linea && stage->linea_fd >= 0)
		native_linea(&stage->linea, -1, 0xa000, &regs, ortho_linea_entries);
	long rc = (long)Psetunimpl(PTOS_LINE_A_FIRST, image_trap(bp, ortho_linea_stub));
	return rc < 0 ? rc : 0;
}
