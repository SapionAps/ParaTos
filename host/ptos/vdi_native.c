#include "host.h"
#include "vdi.h"

#ifdef PARATOS_PTOS_VDI
#include <stdlib.h>
#include <string.h>
#include "gemerror.h"
#include "libvdi_driver.h"
#include "libvdi_surface.h"

#ifdef PARATOS_GUEST_AES
#include "aes_host.h"
#endif

/* The launcher delegates a CDIS descriptor to the emulator. Each guest's
 * virtual workstation retains that mapping independently. */
static int32_t open_guest(VDIPB *pb)
{
#ifdef PARATOS_GUEST_AES
	int32_t result = ptos_aes_vdi_open_guest(pb);
	if (result != PTOS_ENOSYS) return result;
#endif
	const char *descriptor = getenv("PTOS_VDI_SURFACE");
	if (!descriptor || !*descriptor) return PTOS_ENOSYS;
	int32_t fd = 0;
	for (; *descriptor; ++descriptor) {
		int digit = *descriptor - '0';
		if (*descriptor < '0' || *descriptor > '9') return PTOS_EINVAL;
		if (fd > (INT32_MAX - digit) / 10) return PTOS_EINVAL;
		fd = fd * 10 + digit;
	}
	VDI_SURFACE *surface;
	int32_t status = vdi_surface_map(fd, 0, 0, &surface);
	if (status < 0) return status;
	short parent_control[15] = {1, 0, 0, 11};
	short input[11] = {1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 2};
	VDIPB parent = {parent_control, input, NULL, pb->intout, pb->ptsout};
	vdi_open_surface(&parent, surface, NULL);
	vdi_surface_unmap(surface);
	if (!parent_control[6]) return EUNDEV;
	pb->control[6] = parent_control[6];
	status = vdi_call(pb);
	parent_control[0] = 2;
	(void)vdi_call(&parent);
	return status;
}

static MFDB native_form(const paratos_vdi_fdb *form)
{
	return (MFDB){form->address, form->width, form->height, form->stride,
		form->standard, form->planes, form->reserved[0], form->reserved[1], form->reserved[2]};
}
#endif

int32_t ptos_native_vdi(paratos_vdi_pb *block)
{
#ifdef PARATOS_PTOS_VDI
	paratos_vdi_control *guest = block->control;
	short words[15] = {guest->code, guest->nptsin, 0, guest->nintin, 0, guest->subcode, guest->handle};
	VDIPB native = {words, block->intin, block->ptsin, block->intout, block->ptsout};
	MFDB source, destination;
	if (guest->code == VDI_COPY || guest->code == VDI_TRANSFORM || guest->code == VDI_TRANSPARENT) {
		source = native_form(guest->args.raster.source);
		destination = native_form(guest->args.raster.destination);
		MFDB *src = &source, *dst = &destination;
		memcpy(words + 7, &src, sizeof(src));
		memcpy(words + 7 + sizeof(src) / sizeof(*words), &dst, sizeof(dst));
	}
	int32_t result = guest->code == VDI_OPEN ? open_guest(&native) : vdi_call(&native);
	if (result < 0) return result;
	guest->nptsout = words[2];
	guest->nintout = words[4];
	guest->handle = (guest->code == VDI_CLOSE || guest->code == 2) ? 0 : words[6];
	if (guest->code == VDI_TRANSFORM) guest->args.raster.destination->standard = destination.fd_stand;
	return result;
#else
	(void)block;
	return PTOS_ENOSYS;
#endif
}
