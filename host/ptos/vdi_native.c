#include "host.h"
#include "vdi.h"

#ifdef PARATOS_PTOS_VDI
#include <stdlib.h>
#include <string.h>
#include "cdisbind.h"
#include "gemerror.h"
#include "libvdi_driver.h"
#include "libvdi_surface.h"

#include "aes_classic.h"

#ifdef PARATOS_GUEST_AES
#include "aes_host.h"
#endif

/* The launcher delegates a CDIS descriptor to the emulator. Each guest's
 * virtual workstation retains that mapping independently. */
static int32_t open_guest(VDIPB *pb, CDIS_LAYOUT *layout)
{
#ifdef PARATOS_GUEST_AES
	int32_t result = ptos_aes_vdi_open_guest(pb);
	if (result != PTOS_ENOSYS) return result;
#endif
#ifdef PARATOS_NATIVE_AES
	int16_t workstation = ptos_aes_classic_workstation();
	if (workstation > 0 && pb->control[6] == workstation)
		return vdi_call(pb);
#endif
	const char *descriptor = getenv("PTOS_VDI_SURFACE");
	if (!descriptor || !*descriptor) return PTOS_ENOSYS;
	int fd = 0;
	for (; *descriptor; ++descriptor) {
		if (*descriptor < '0' || *descriptor > '9') return PTOS_EINVAL;
		fd = fd * 10 + *descriptor - '0';
		if (fd > INT16_MAX) return PTOS_EINVAL;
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
	if (status >= 0 && layout) {
		CDIS_SURFACE surface_info;
		if (!cdis_call(CDIS_SURFACE_INFO, &surface_info, sizeof(surface_info), fd))
			*layout = surface_info.layout;
	}
	parent_control[0] = 2;
	(void)vdi_call(&parent);
	return status;
}

int32_t ptos_native_vdi_open_linea(int16_t *handle, uint32_t *width,
	uint32_t *height, uint32_t *stride)
{
	short control[15] = {VDI_OPEN, 0, 0, 11};
	short input[11] = {1,1,1,1,1,1,1,1,1,1,2};
	short device[45] = {0}, sizes[12];
	VDIPB pb = {control, input, NULL, device, sizes};
	CDIS_LAYOUT layout = {0};
	int32_t result = open_guest(&pb, &layout);
	if (result < 0) return result;
	if (control[6] <= 0) return PTOS_ENOSYS;
	/* A surface workstation reports the logical display size through
	 * VDI. The delegated backing's geometry is available through CDIS. */
	*width = layout.width ? layout.width : (uint32_t)(device[0] + 1);
	*height = layout.height ? layout.height : (uint32_t)(device[1] + 1);
	*stride = layout.stride ? layout.stride : *width * 4;
	if (!*width || *width > INT16_MAX || !*height || *height > INT16_MAX ||
		*stride > UINT16_MAX) {
		control[0] = VDI_CLOSE;
		(void)vdi_call(&pb);
		return PTOS_ERANGE;
	}
	*handle = control[6];
	return 0;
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
	int32_t result = guest->code == VDI_OPEN ? open_guest(&native, NULL) : vdi_call(&native);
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
