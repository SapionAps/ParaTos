#include <stdio.h>
#include <stdlib.h>
#include "aes_host.h"
#include "aes_image.h"
#include "host.h"
#include "guest.h"
#include "memory.h"
#include "vdi.h"
#include "libvdi_driver.h"
#include "libvdi_surface.h"
#include "libvdi_display.h"
#include "vdi_binding.h"

typedef struct render_resource {
	struct render_resource *next;
	uint32_t owner, token;
	VDI_RENDER_CONTEXT *context;
	VDI_SURFACE *surface;
	int fd, pid;
} render_resource;

static render_resource *resources;
static uint32_t last_token;

static render_resource *create_resource(void)
{
	if (last_token == INT32_MAX) return NULL;
	render_resource *resource = calloc(1,sizeof(*resource));
	if (!resource) return NULL;
	resource->owner = ptos_process;
	resource->token = ++last_token;
	resource->fd = -1;
	resource->pid = ptos_call(GEMDOS_OP_PGETPID,0,0,0,0);
	resource->next = resources;
	resources = resource;
	return resource;
}

static render_resource *find_resource(uint64_t token)
{
	for (render_resource *r = resources; r; r = r->next)
		if (r->owner == ptos_process && r->token == token) return r;
	return NULL;
}

static void forget_resource(render_resource *resource)
{
	for (render_resource **at = &resources; *at; at = &(*at)->next) {
		if (*at != resource) continue;
		*at = resource->next;
		free(resource);
		return;
	}
}

void ptos_aes_vdi_drop(uint32_t image)
{
	render_resource **at = &resources;
	while (*at) {
		render_resource *r = *at;
		if (r->owner != image) {
			at = &r->next;
			continue;
		}
		if (r->context) vdi_context_release(r->context);
		if (r->surface) vdi_surface_unmap(r->surface);
		if (r->fd >= 0 && r->owner == ptos_process &&
			r->pid == ptos_call(GEMDOS_OP_PGETPID,0,0,0,0))
			aes_vdi_surface_close(r->fd);
		*at = r->next;
		free(r);
	}
}

int ptos_aes_vdi_private_fd(int16_t fd)
{
	for (render_resource *r = resources; r; r = r->next)
		if (r->fd == fd && r->pid == ptos_call(GEMDOS_OP_PGETPID,0,0,0,0))
			return 1;
	return 0;
}

int32_t ptos_aes_surface_fd(uint64_t token)
{
	render_resource *r = find_resource(token);
	return r && r->fd >= 0 ? r->fd : PTOS_EIHNDL;
}

static int read_words(uint64_t address, short *out, unsigned count)
{
	if (!ptos_aes_span(address,count * 2,0)) return 0;
	for (unsigned i = 0; i < count; ++i)
		out[i] = m68k_read_memory_16(address + 2*i);
	return 1;
}

static void write_words(uint32_t address, const short *words, unsigned count)
{
	for (unsigned i = 0; i < count; ++i)
		m68k_write_memory_16(address + 2*i,words[i]);
}

static int32_t open_image_workstation(unsigned child, const uint64_t a[6])
{
	if (!ptos_aes_span(a[1],90,1) || !ptos_aes_span(a[2],24,1)) return PTOS_EIMBA;
	short device[45] = {0}, sizes[12] = {0}, handle;
	if (child) {
		if (a[0] > INT16_MAX || !ptos_vdi_owns(a[0],0)) return PTOS_EIHNDL;
		handle = aes_vdi_open_child(a[0],device,sizes);
	} else {
		render_resource *r = find_resource(a[0]);
		if (!r || !r->context) return PTOS_EIHNDL;
		handle = aes_vdi_open_context(r->context,device,sizes);
	}
	int32_t result = ptos_vdi_adopt(handle,child ? VDI_CLOSE : 2);
	if (result < 0) return result;
	write_words(a[1],device,45);
	write_words(a[2],sizes,12);
	return result;
}

int32_t ptos_aes_vdi_open_guest(void *block)
{
	VDIPB *pb = block;
	if (ptos_vdi_owns(pb->control[6],0)) return vdi_call(pb);
	for (render_resource *r = resources; r; r = r->next) {
		if (r->owner != ptos_process || !r->context) continue;
		short device[45], sizes[12];
		short parent = aes_vdi_open_context(r->context,device,sizes);
		if (!parent) return PTOS_ENSMEM;
		pb->control[6] = parent;
		int32_t result = vdi_call(pb);
		aes_vdi_command(parent,2,0,0,NULL,NULL,NULL,NULL);
		return result;
	}
	return PTOS_ENOSYS;
}

static int32_t create_surface(unsigned format, const uint64_t a[6])
{
	if (!a[0] || a[0] > INT16_MAX || !a[1] || a[1] > INT16_MAX)
		return PTOS_EINVAL;
	if (!ptos_aes_span(a[2],4,1) || !ptos_aes_span(a[3],4,1)) return PTOS_EIMBA;
	render_resource *r = create_resource();
	if (!r) return PTOS_ENSMEM;
	int32_t result = aes_vdi_surface_create(a[0],a[1],format,&r->fd,&r->surface);
	if (result < 0) {
		forget_resource(r);
		return result;
	}
	result = ptos_call(0x104,r->fd,FD_CLOEXEC | FD_CLOFORK,F_SETFD,0);
	if (result < 0) {
		vdi_surface_unmap(r->surface);
		aes_vdi_surface_close(r->fd);
		forget_resource(r);
		return result;
	}
	m68k_write_memory_32(a[2],r->token);
	m68k_write_memory_32(a[3],r->token);
	return result;
}

int32_t ptos_aes_vdi_call(unsigned service, unsigned operation, const uint64_t a[6])
{
	render_resource *r = find_resource(a[0]), *other;
	short clip[4], points[8];
	switch (service) {
	case AES_HOST_VDI_OPEN: return open_image_workstation(operation,a);
	case AES_HOST_VDI_CALL:
		return a[0] <= UINT32_MAX ? ptos_vdi(a[0]) : PTOS_EIMBA;
	case AES_HOST_VDI_COPY:
		if (a[0] > INT16_MAX || !ptos_vdi_owns(a[0],0)) return PTOS_EIHNDL;
		if (!read_words(a[1],points,8) || !read_words(a[2],clip,4)) return PTOS_EIMBA;
		return aes_vdi_copy_region(a[0],points,clip);
	case AES_HOST_DISPLAY_METRICS: {
		VDI_DISPLAY_METRICS m;
		if (!ptos_aes_span(a[0],14,1)) return PTOS_EIMBA;
		int32_t result = vdi_display_metrics(&m);
		if (!result) {
			short words[] = {m.width,m.height,m.pixel_width,m.pixel_height,m.cell_width,m.cell_height,m.pens};
			write_words(a[0],words,7);
		}
		return result;
	}
	case AES_HOST_SURFACE_CREATE: return create_surface(operation,a);
	case AES_HOST_SURFACE_UNMAP:
		if (!r || !r->surface) return PTOS_EIHNDL;
		vdi_surface_unmap(r->surface);
		r->surface = NULL;
		if (r->fd < 0) forget_resource(r);
		return 0;
	case AES_HOST_SURFACE_CLOSE:
		if (!r || r->fd < 0) return PTOS_EIHNDL;
		aes_vdi_surface_close(r->fd);
		r->fd = -1;
		if (!r->surface) forget_resource(r);
		return 0;
	case AES_HOST_SURFACE_COPY:
		other = find_resource(a[1]);
		if (!r || !r->surface || !other || !other->surface) return PTOS_EIHNDL;
		vdi_surface_copy_overlap(r->surface,other->surface,(int16_t)a[2],(int16_t)a[3]);
		return 0;
	case AES_HOST_CONTEXT_CREATE:
		r = create_resource();
		if (!r) return PTOS_ENSMEM;
		r->context = vdi_context_create();
		if (!r->context) {
			forget_resource(r);
			return PTOS_ENSMEM;
		}
		return r->token;
	case AES_HOST_CONTEXT_RELEASE:
		if (!r || !r->context) return PTOS_EIHNDL;
		vdi_context_release(r->context);
		forget_resource(r);
		return 0;
	case AES_HOST_CONTEXT_BEGIN:
		other = find_resource(a[1]);
		if (!r || !r->context || !other || !other->surface) return PTOS_EIHNDL;
		if (a[4] && !read_words(a[4],clip,4)) return PTOS_EIMBA;
		return vdi_context_begin(r->context,other->surface,(int16_t)a[2],(int16_t)a[3],a[4] ? clip : NULL);
	case AES_HOST_CONTEXT_END:
		return r && r->context ? vdi_context_end(r->context,(int32_t)a[1]) : PTOS_EIHNDL;
	case AES_HOST_CONTEXT_REVOKE:
		other = find_resource(a[1]);
		if (!r || !r->context || !other || !other->surface) return PTOS_EIHNDL;
		vdi_context_revoke_surface(r->context,other->surface);
		return 0;
	case AES_HOST_CONTEXT_RESET:
		if (!r || !r->context) return PTOS_EIHNDL;
		vdi_context_reset(r->context);
		return 0;
	default: return PTOS_ENOSYS;
	}
}
