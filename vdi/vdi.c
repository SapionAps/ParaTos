#include <stddef.h>
#include <stdlib.h>
#include "vdi.h"

/* Both host memory implementations provide the Musashi accessors. */
unsigned int m68k_read_memory_16(unsigned int address);
unsigned int m68k_read_memory_32(unsigned int address);
void m68k_write_memory_16(unsigned int address, unsigned int value);
void m68k_write_memory_32(unsigned int address, unsigned int value);

#if UINTPTR_MAX == UINT32_MAX
_Static_assert(sizeof(paratos_vdi_control) == 28, "native VDI control size");
_Static_assert(offsetof(paratos_vdi_control, args) == 16, "native VDI pointer alignment");
_Static_assert(sizeof(paratos_vdi_pb) == 20, "native VDI parameter block size");
_Static_assert(sizeof(paratos_vdi_fdb) == 20, "native MFDB size");
#endif

typedef struct bitmap {
	paratos_vdi_fdb native;
	uint32_t descriptor, address, bytes;
	void *copy;
} bitmap;

static int range(const paratos_vdi_host *host, uint32_t address, uint32_t bytes, int writing)
{
	return !bytes || (!(address & 1) && bytes <= UINT32_MAX - address &&
		host->range(address, bytes, writing));
}

/* Output counts are operation results, never guest-supplied capacities. */
static int32_t shape(paratos_vdi_control *c, int *ni, int *np)
{
	int input = 0, points = 0;
	*ni = *np = 0;
	if (c->nintin < 0 || c->nptsin < 0) return VDI_EINVAL;
	/* Classic bindings leave unused subcodes behind. The native client
	 * requires them zeroed. GDP and the Bezier polyline selector are real
	 * variants; never silently reinterpret those as ordinary operations. */
	if (c->code == VDI_POLYLINE && c->subcode == 13) return VDI_ENOSYS;
	if (c->code != VDI_GDP) c->subcode = 0;
	switch (c->code)
	{
	case VDI_OPEN: input = 11; *ni = 45; *np = 6; break;
	#ifdef PARATOS_GUEST_AES
	case 2: /* Physical workstation explicitly opened by the guest AES image. */
#endif
	case VDI_CLOSE: case VDI_HIDE_CURSOR: break;
	case VDI_POLYLINE:
		if (c->nptsin < 2 || c->nptsin > VDI_MAX_POINTS) return VDI_EINVAL;
		points = c->nptsin; break;
	case VDI_TEXT:
		if (c->nintin > VDI_MAX_INTEGERS) return VDI_EINVAL;
		input = c->nintin; points = 1; break;
	case VDI_GDP:
		if (c->subcode == VDI_GDP_BAR || c->subcode == VDI_GDP_ELLIPSE) {
			points = 2;
			break;
		}
		if (c->subcode != VDI_GDP_JUSTIFIED) return VDI_ENOSYS;
		if (c->nintin < 2 || c->nintin > VDI_MAX_INTEGERS ||
		    (c->nptsin != 2 && c->nptsin != 3)) return VDI_EINVAL;
		input = c->nintin; points = c->nptsin; break;
	case VDI_TEXT_HEIGHT: points = 1; *np = 2; break;
	case VDI_TEXT_POINT: input = 1; *ni = 1; *np = 2; break;
	case VDI_LINE_WIDTH: case VDI_MARKER_HEIGHT: points = 1; *np = 1; break;
	case VDI_LINE_TYPE: case VDI_LINE_COLOR: case VDI_TEXT_COLOR:
	case VDI_MARKER_TYPE: case VDI_MARKER_COLOR:
	case VDI_FILL_INTERIOR: case VDI_FILL_STYLE: case VDI_FILL_COLOR:
	case VDI_FILL_PERIMETER: case VDI_TEXT_ROTATION: case VDI_TEXT_FONT: case VDI_TEXT_EFFECTS:
	case VDI_WRITE_MODE: input = 1; *ni = 1; break;
	case VDI_TEXT_ALIGNMENT: case VDI_LINE_ENDS: input = 2; *ni = 2; break;
	case VDI_SET_PALETTE_COLOR: input = 4; break;
	case VDI_QUERY_PALETTE_COLOR: input = 2; *ni = 4; break;
	case VDI_LOAD_FONTS: case VDI_UNLOAD_FONTS:
		if (c->nintin > 1) return VDI_EINVAL;
		input = c->nintin;
		*ni = c->code == VDI_LOAD_FONTS;
		break;
	case VDI_LINE_ATTRIBUTES: case VDI_MARKER_ATTRIBUTES: *ni = 3; *np = 1; break;
	case VDI_FILL_ATTRIBUTES: *ni = 5; break;
	case VDI_TEXT_ATTRIBUTES: *ni = 6; *np = 2; break;
	case VDI_INQUIRE: input = 1; *ni = 45; *np = 6; break;
	case VDI_PIXEL: points = 1; *ni = 2; break;
	case VDI_COPY: input = 1; points = 4; break;
	case VDI_TRANSFORM: break;
	case VDI_TRANSPARENT: input = 3; points = 4; break;
	case VDI_LINE_PATTERN: input = 1; break;
	case VDI_RECTANGLE: points = 2; break;
	case VDI_TEXT_EXTENT:
		if (c->nintin > VDI_MAX_INTEGERS) return VDI_EINVAL;
		input = c->nintin; *np = 4; break;
	case VDI_TEXT_WIDTH: input = 1; *ni = 1; *np = 3; break;
	case VDI_FONT_INFO: *ni = 2; *np = 5; break;
	case VDI_QUERY_MOUSE: *ni = 1; *np = 1; break;
	case VDI_QUERY_KEY_STATE: *ni = 1; break;
	case VDI_SHOW_CURSOR: case VDI_CLIP:
		/* Classic VDI reads intin[0] even when the binding reports zero words. */
		if (c->nintin == 0) c->nintin = 1;
		input = 1;
		if (c->code == VDI_CLIP && c->nptsin != 0) points = 2;
		break;
	/* Font chains and 68k callback addresses cannot be native pointers. */
	default: return VDI_ENOSYS;
	}
	return c->nintin == input && c->nptsin == points ? 0 : VDI_EINVAL;
}

static void read_words(uint32_t address, int16_t *words, unsigned int count)
{
	for (unsigned int i = 0; i < count; i++) words[i] = m68k_read_memory_16(address + i * 2);
}

static void write_words(uint32_t address, const int16_t *words, unsigned int count)
{
	for (unsigned int i = 0; i < count; i++) m68k_write_memory_16(address + i * 2, (uint16_t)words[i]);
}

static unsigned int bitmap_pixel_bytes(const paratos_vdi_fdb *form)
{
	if (!form->standard && (form->planes == 16 || form->planes == 32))
		return form->planes / 8;
	return 0;
}

static int32_t bitmap_shape(bitmap *b, uint32_t descriptor, const paratos_vdi_host *host, int writing, int update)
{
	if (!range(host, descriptor, 20, update)) return VDI_EIMBA;
	b->descriptor = descriptor;
	b->address = m68k_read_memory_32(descriptor);
	paratos_vdi_fdb *f = &b->native;
	f->width = m68k_read_memory_16(descriptor + 4);
	f->height = m68k_read_memory_16(descriptor + 6);
	f->stride = m68k_read_memory_16(descriptor + 8);
	f->standard = m68k_read_memory_16(descriptor + 10);
	f->planes = m68k_read_memory_16(descriptor + 12);
	for (unsigned int i = 0; i < 3; i++) f->reserved[i] = m68k_read_memory_16(descriptor + 14 + i * 2);
	if (!b->address) return 0; /* A screen MFDB has no userspace bitmap. */
	if (f->width <= 0 || f->height <= 0 || f->stride <= 0 || f->planes <= 0 || f->planes > 32 ||
		(f->standard != 0 && f->standard != 1) || f->reserved[0] || f->reserved[1] || f->reserved[2] ||
		(uint32_t)f->stride * 16 < (uint32_t)f->width) return VDI_EINVAL;
	/* MFDB rows include padding through fd_wdwidth, even for packed pixels. */
	uint64_t stride = (uint64_t)f->stride * 2 * f->planes;
	uint64_t bytes = stride * f->height;
	if (bytes > VDI_MAX_BITMAP) return VDI_EINVAL;
	b->bytes = bytes;
	return range(host, b->address, b->bytes, writing) ? 0 : VDI_EIMBA;
}

static int32_t snapshot(bitmap *b)
{
	if (!b->bytes) return 0;
	b->copy = malloc(b->bytes);
	if (!b->copy) return VDI_ENSMEM;
	b->native.address = b->copy;
	unsigned int pixel_bytes = bitmap_pixel_bytes(&b->native);
	if (pixel_bytes) {
		uint8_t *pixels = b->copy;
		for (uint32_t at = 0; at < b->bytes; at += pixel_bytes) {
			uint32_t pixel = pixel_bytes == 2 ? m68k_read_memory_16(b->address + at) :
				m68k_read_memory_32(b->address + at);
			for (unsigned int i = 0; i < pixel_bytes; ++i) pixels[at + i] = pixel >> (i * 8);
		}
	} else {
		for (uint32_t at = 0; at < b->bytes; at += 2)
			((uint16_t *)b->copy)[at / 2] = m68k_read_memory_16(b->address + at);
	}
	return 0;
}

static void commit_bitmap(const bitmap *b)
{
	/* v_trnfm can change the layout. Use the resulting format for writeback. */
	unsigned int pixel_bytes = bitmap_pixel_bytes(&b->native);
	if (pixel_bytes) {
		const uint8_t *pixels = b->copy;
		for (uint32_t at = 0; at < b->bytes; at += pixel_bytes) {
			uint32_t pixel = 0;
			for (unsigned int i = 0; i < pixel_bytes; ++i) pixel |= (uint32_t)pixels[at + i] << (i * 8);
			if (pixel_bytes == 2) m68k_write_memory_16(b->address + at, pixel);
			else m68k_write_memory_32(b->address + at, pixel);
		}
	} else {
		for (uint32_t at = 0; at < b->bytes; at += 2)
			m68k_write_memory_16(b->address + at, ((const uint16_t *)b->copy)[at / 2]);
	}
}

int32_t paratos_vdi_marshal(uint32_t address, const paratos_vdi_host *host)
{
	if (!range(host, address, 20, 0)) return VDI_EIMBA;
	uint32_t pointers[5];
	for (unsigned int i = 0; i < 5; i++) pointers[i] = m68k_read_memory_32(address + i * 4);
	if (!range(host, pointers[0], 24, 1)) return VDI_EIMBA;
	int16_t original[12];
	read_words(pointers[0], original, 12);
	paratos_vdi_control control = {.code = original[0], .nptsin = original[1],
		.nintin = original[3], .subcode = original[5], .handle = original[6]};
	int ni, np;
	int32_t result = shape(&control, &ni, &np);
	if (result < 0) return result;
	if (!range(host, pointers[1], control.nintin * 2u, 0) ||
		!range(host, pointers[2], control.nptsin * 4u, 0) ||
		!range(host, pointers[3], ni * 2u, 1) || !range(host, pointers[4], np * 4u, 1)) return VDI_EIMBA;
	int16_t input[VDI_MAX_INTEGERS] = {0}, points[VDI_MAX_POINTS * 2] = {0};
	int16_t output[45] = {0}, outpoints[12] = {0};
	read_words(pointers[1], input, control.nintin);
	if (control.code == VDI_CLIP && input[0] && control.nptsin == 0)
		return VDI_EINVAL;
	read_words(pointers[2], points, control.nptsin * 2);
	/* Some classic callers omit the font selector. Native VDI takes one
	 * integer, so use the zero-initialized selector after copying guest input. */
	if (control.code == VDI_LOAD_FONTS || control.code == VDI_UNLOAD_FONTS)
		control.nintin = 1;
	/* Some bindings include a spare third point for v_justified. */
	if (control.code == VDI_GDP && control.subcode == VDI_GDP_JUSTIFIED)
		control.nptsin = 2;
	paratos_vdi_pb block = {&control, input, points, output, outpoints};
	bitmap source = {0}, destination = {0};
	int operation = control.code;
	int raster = operation == VDI_COPY || operation == VDI_TRANSFORM || operation == VDI_TRANSPARENT;
	if (raster)
	{
		/* Classic pointers start at byte 14; native pointers start at 16. */
		result = bitmap_shape(&source, m68k_read_memory_32(pointers[0] + 14), host, 0, 0);
		if (result >= 0) result = bitmap_shape(&destination, m68k_read_memory_32(pointers[0] + 18), host, 1, operation == VDI_TRANSFORM);
		if (result >= 0) result = snapshot(&source);
		if (result >= 0) result = snapshot(&destination);
		if (result < 0) goto done;
		control.args.raster.source = &source.native;
		control.args.raster.destination = &destination.native;
	}
	result = host->call(&block);
	/* Temporary substitute for a screen readback without a bound surface. */
	if (result == VDI_EACCDN && operation == VDI_COPY && !source.address &&
	    destination.address && bitmap_pixel_bytes(&destination.native) == 4) {
		const paratos_vdi_fdb *form = &destination.native;
		int left = points[4] < points[6] ? points[4] : points[6];
		int right = points[4] > points[6] ? points[4] : points[6];
		int top = points[5] < points[7] ? points[5] : points[7];
		int bottom = points[5] > points[7] ? points[5] : points[7];
		if (left < 0) left = 0;
		if (top < 0) top = 0;
		if (right >= form->width) right = form->width - 1;
		if (bottom >= form->height) bottom = form->height - 1;
		for (int y = top; y <= bottom; y++)
			for (int x = left; x <= right; x++)
				m68k_write_memory_32(destination.address + y * form->stride * 64 + x * 4, 0x00ffffff);
		m68k_write_memory_16(pointers[0] + 4, 0);
		m68k_write_memory_16(pointers[0] + 8, 0);
		result = 0;
		goto done;
	}
	if (result < 0) goto done;
	if (control.nintout < 0 || control.nintout > ni || control.nptsout < 0 || control.nptsout > np ||
		(operation == VDI_TRANSFORM && (destination.native.standard < 0 || destination.native.standard > 1)))
	{
		result = VDI_EINVAL; goto done;
	}
	/* All input and writable ranges were checked before the host operation.
 * Commit only the descriptor's defined output; never expose native pointers. */
	if (raster) commit_bitmap(&destination);
	if (operation == VDI_TRANSFORM)
		m68k_write_memory_16(destination.descriptor + 10, destination.native.standard);
	write_words(pointers[3], output, control.nintout);
	write_words(pointers[4], outpoints, control.nptsout * 2);
	/* Input/pointer/filler words can alias valid guest output buffers. */
	m68k_write_memory_16(pointers[0] + 4, (uint16_t)control.nptsout);
	m68k_write_memory_16(pointers[0] + 8, (uint16_t)control.nintout);
	m68k_write_memory_16(pointers[0] + 12, (uint16_t)control.handle);
done:
	free(source.copy); free(destination.copy);
	return result;
}
