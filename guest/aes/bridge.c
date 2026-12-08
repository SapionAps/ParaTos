/* Guest ABI stubs. The native host never interprets an AES parameter block. */
#include "emutos.h"
#include "gemsuper.h"
#include "transport.h"
#include "vdi_binding.h"
#include "libvdi_display.h"
#include "image.h"
#include "pexecve.h"
#include <string.h>

static LONG host_call(ULONG service, ULONG operation, UQUAD a, UQUAD b, UQUAD c,
                      UQUAD d, UQUAD e, UQUAD f)
{
    const UQUAD arguments[7] = {operation, a, b, c, d, e, f};
    register ULONG d0 __asm__("d0") = AES_HOST_TRAP;
    register ULONG d1 __asm__("d1") = service;
    register const UQUAD *d2 __asm__("d2") = arguments;
    __asm__ volatile ("trap #2" : "+d"(d0) : "d"(d1), "d"(d2) : "memory", "cc");
    return (LONG)d0;
}

LONG cuis_call6(ULONG function, UQUAD a, UQUAD b, UQUAD c, UQUAD d, UQUAD e, UQUAD f)
{
    return host_call(AES_HOST_CUIS,function,a,b,c,d,e,f);
}

LONG cuis_call(ULONG function, LONG handle)
{
    return cuis_call6(function,(QUAD)handle,0,0,0,0,0);
}

LONG cuis_call5(ULONG function, LONG a, LONG b, LONG c, LONG d, LONG e)
{
    return cuis_call6(function,(QUAD)a,(QUAD)b,(QUAD)c,(QUAD)d,(QUAD)e,0);
}

UQUAD aes_gemdos_call5(ULONG function, UQUAD a, UQUAD b, UQUAD c, UQUAD d, UQUAD e)
{
    return (QUAD)host_call(AES_HOST_GEMDOS,function,a,b,c,d,e,0);
}

UQUAD aes_gemdos_call4(ULONG function, UQUAD a, UQUAD b, UQUAD c, UQUAD d)
{
    return aes_gemdos_call5(function,a,b,c,d,0);
}

UQUAD aes_gemdos_call(ULONG function, UQUAD a, UQUAD b, UQUAD c)
{
    return aes_gemdos_call4(function,a,b,c,0);
}

LONG aes_process_call(ULONG function)
{
    return (LONG)aes_gemdos_call(function,0,0,0);
}

UQUAD aes_memory_call(ULONG function, UQUAD argument)
{
    return aes_gemdos_call(function,argument,0,0);
}

LONG aes_drive_map(void)
{
    return host_call(AES_HOST_DRVMAP,0,0,0,0,0,0,0);
}

extern char **environ;

/* The image has no separate CRT startup. libc's per-image environ points
 * into the classic environment, stopping before the trailing ARGV record. */
static void import_environment(const AES_PRG_LAUNCH *launch)
{
    size_t i, end, count, limit = launch->environment_bytes;
    const char *flat = launch->environment;
    char **vector;
    if (environ) return;
    for (i = 0, count = 0; i < limit && flat[i] && count < PEXECVE_MAX_ENTRIES;) {
        for (end = i; end < limit && flat[end]; end++) ;
        if (end == limit || (end-i >= 5 && !memcmp(flat+i,"ARGV=",5))) break;
        count++;
        i = end+1;
    }
    vector = (char **)(uintptr_t)aes_memory_call(0x48,(count+1)*sizeof(*vector));
    if ((LONG)(uintptr_t)vector <= 0) return;
    for (i = 0, end = 0; end < count; end++) {
        vector[end] = (char *)(flat+i);
        i += strlen(flat+i)+1;
    }
    vector[count] = NULL;
    environ = vector;
}

LONG aes_guest_entry(AESPB *pb)
{
    char command[PEXECVE_PATH_MAX];
    AES_PRG_LAUNCH launch;
    LONG result = host_call(AES_HOST_LAUNCH,0,(uintptr_t)&launch,
                            (uintptr_t)command,sizeof(command),0,0,0);
    if (result < 0) return result;
    import_environment(&launch);
    return aes_prg(pb, &launch);
}

/* The host returns positive opaque, image-local handles rather than pointers. */
VDI_RENDER_CONTEXT *vdi_context_create(void)
{
    LONG result = host_call(AES_HOST_CONTEXT_CREATE,0,0,0,0,0,0,0);
    return result > 0 ? (VDI_RENDER_CONTEXT *)(uintptr_t)result : NULL;
}

void vdi_context_release(VDI_RENDER_CONTEXT *context)
{
    host_call(AES_HOST_CONTEXT_RELEASE,0,(uintptr_t)context,0,0,0,0,0);
}

int32_t vdi_context_begin(VDI_RENDER_CONTEXT *context, VDI_SURFACE *surface,
                          int16_t x, int16_t y, const int16_t clip[4])
{
    return host_call(AES_HOST_CONTEXT_BEGIN,0,(uintptr_t)context,(uintptr_t)surface,
                     (QUAD)x,(QUAD)y,(uintptr_t)clip,0);
}

int32_t vdi_context_end(VDI_RENDER_CONTEXT *context, int32_t token)
{
    return host_call(AES_HOST_CONTEXT_END,0,(uintptr_t)context,token,0,0,0,0);
}

void vdi_context_revoke_surface(VDI_RENDER_CONTEXT *context, VDI_SURFACE *surface)
{
    host_call(AES_HOST_CONTEXT_REVOKE,0,(uintptr_t)context,(uintptr_t)surface,0,0,0,0);
}

void vdi_context_reset(VDI_RENDER_CONTEXT *context)
{
    host_call(AES_HOST_CONTEXT_RESET,0,(uintptr_t)context,0,0,0,0,0);
}

short aes_vdi_open_context(VDI_RENDER_CONTEXT *context, short device[45], short sizes[12])
{
    LONG result = host_call(AES_HOST_VDI_OPEN,0,(uintptr_t)context,
                            (uintptr_t)device,(uintptr_t)sizes,0,0,0);
    return result > 0 ? result : 0;
}

short aes_vdi_open_child(short parent, short device[45], short sizes[12])
{
    LONG result = host_call(AES_HOST_VDI_OPEN,1,parent,(uintptr_t)device,(uintptr_t)sizes,0,0,0);
    return result > 0 ? result : 0;
}

int32_t aes_vdi_command(short handle, short opcode, short point_count, short int_count,
                        const short *points, const short *input, short *out, short *outpoints)
{
    /* Classic VDIPB uses five 32-bit addresses. Keep the table in guest RAM. */
    short control[15] = {opcode, point_count, 0, int_count, 0, 0, handle};
    short scratch[45], scratchpoints[12];
    const void *pb[5] = {control, input, points, out ? out : scratch, outpoints ? outpoints : scratchpoints};
    return host_call(AES_HOST_VDI_CALL,0,(uintptr_t)pb,0,0,0,0,0);
}

int32_t aes_vdi_copy_region(short handle, const short points[8], const short clip[4])
{
    return host_call(AES_HOST_VDI_COPY,0,handle,(uintptr_t)points,(uintptr_t)clip,0,0,0);
}

int32_t aes_vdi_surface_create(int16_t width, int16_t height, uint32_t format,
                              int *fd, VDI_SURFACE **surface)
{
    return host_call(AES_HOST_SURFACE_CREATE,format,width,height,
                     (uintptr_t)fd,(uintptr_t)surface,0,0);
}

void aes_vdi_surface_unmap(VDI_SURFACE *surface)
{
    host_call(AES_HOST_SURFACE_UNMAP,0,(uintptr_t)surface,0,0,0,0,0);
}

void aes_vdi_surface_close(int fd)
{
    host_call(AES_HOST_SURFACE_CLOSE,0,fd,0,0,0,0,0);
}

void vdi_surface_copy_overlap(VDI_SURFACE *dst, const VDI_SURFACE *src, int16_t dx, int16_t dy)
{
    host_call(AES_HOST_SURFACE_COPY,0,(uintptr_t)dst,(uintptr_t)src,(QUAD)dx,(QUAD)dy,0,0);
}

int32_t vdi_display_metrics(VDI_DISPLAY_METRICS *metrics)
{
    return host_call(AES_HOST_DISPLAY_METRICS,0,(uintptr_t)metrics,0,0,0,0,0);
}

/* This image has no ELF startup vector. Classic startup uses aes_prg(). */
unsigned long getauxval(unsigned long type)
{
    (void)type;
    return 0;
}

uint32_t __ptos_entry_type(void)
{
    return 0;
}
