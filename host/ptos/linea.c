#include <stdlib.h>
#include <string.h>

#include "cdisbind.h"
#include "guest.h"
#include "host.h"
#include "m68k.h"
#include "memory.h"
#include "vdi.h"

#ifdef PARATOS_GUEST_AES
#include "aes_host.h"
#endif

/* Classic Line-A layouts are 68k big-endian and contain guest pointers. */
enum {
	LA_TABLE = 910, LA_CONTROL = 1040, LA_INTIN = 1070, LA_PTSIN = 1326,
	LA_INTOUT = 1838, LA_PTSOUT = 2094, LA_FONTS = 2608, LA_ENTRIES = 2624,
	LA_STUBS = 2688, LA_PB = 2752, LA_RASTER_CONTROL = 2772,
	LA_RASTER_INPUT = 2796,
	LA_COLBIT = 24, LA_LSTLIN = 32, LA_LNMASK = 34, LA_WMODE = 36, LA_X1 = 38,
	LA_PATPTR = 46, LA_PATMSK = 50, LA_MFILL = 52, LA_CLIP = 54, LA_XMINCL = 56, LA_COPYTRAN = 116
};

typedef struct linea {
	struct linea *next;
	uint32_t owner, base;
	int16_t handle;
} linea;

static linea *instances;

static int guest_range(uint32_t address, uint32_t bytes, int writing)
{
#ifdef PARATOS_GUEST_AES
	return ptos_aes_span(address, bytes, writing) != NULL;
#else
	(void)writing;
	return ptos_guest_range(address, bytes);
#endif
}

static linea *find_instance(void)
{
	for (linea *p = instances; p; p = p->next)
		if (p->owner == ptos_process) return p;
	return NULL;
}

static void set_geometry(uint32_t table, uint32_t width, uint32_t height, uint32_t stride)
{
	m68k_write_memory_16(table, 32);
	m68k_write_memory_16(table + 2, stride);
	m68k_write_memory_16(table - 2, stride);
	m68k_write_memory_16(table - 4, height);
	m68k_write_memory_16(table - 12, width);
	m68k_write_memory_16(table - 46, 16);
	m68k_write_memory_16(table - 44, width >= 8 ? width / 8 - 1 : 0);
	m68k_write_memory_16(table - 42, height >= 16 ? height / 16 - 1 : 0);
}

static int32_t init_linea(linea **instance)
{
	if (*instance) return 0;
	uint32_t address = ptos_linea_storage(ptos_process);
	if (!address) return PTOS_EIMBA;
	linea *p = calloc(1, sizeof(*p));
	if (!p) return PTOS_ENSMEM;
	p->base = address;
	p->owner = ptos_process;
	p->next = instances;
	instances = *instance = p;

	memset(ptos_guest_buffer(p->base, PTOS_LINEA_BYTES), 0, PTOS_LINEA_BYTES);
	uint32_t table = p->base + LA_TABLE;
	const uint32_t offsets[] = {LA_CONTROL, LA_INTIN, LA_PTSIN, LA_INTOUT, LA_PTSOUT};
	for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++)
		m68k_write_memory_32(table + 4 + 4 * i, p->base + offsets[i]);
	m68k_write_memory_16(table + LA_LNMASK, UINT16_MAX);
	for (unsigned i = 0; i < 16; i++) {
		uint32_t stub = p->base + LA_STUBS + 4 * i;
		m68k_write_memory_32(p->base + LA_ENTRIES + 4 * i, stub);
		m68k_write_memory_16(stub, 0xa000 + i);
		m68k_write_memory_16(stub + 2, 0x4e75); /* RTS */
	}
	CDIS_DISPLAY display = {0};
	int32_t result = cdis_call(CDIS_DISPLAY_INFO, &display, sizeof(display), 0);
	if (result || display.width > UINT16_MAX / 4 || display.height > INT16_MAX)
		display = (CDIS_DISPLAY){0};
	set_geometry(table, display.width, display.height, display.width * 4);
	return 0;
}

static int32_t open_workstation(linea *p)
{
	if (p->handle) return 0;
	uint32_t width, height, stride;
	int32_t result = ptos_native_vdi_open_linea(&p->handle, &width, &height, &stride);
	if (result < 0) return result;
	set_geometry(p->base + LA_TABLE, width, height, stride);
	return 0;
}

static int32_t call(linea *p, int16_t code, int16_t nintin, int16_t nptsin,
	int16_t *input, int16_t *points)
{
	int16_t output[2], sizes[2];
	paratos_vdi_control control = {.code = code, .handle = p->handle,
		.nintin = nintin, .nptsin = nptsin};
	paratos_vdi_pb block = {&control, input, points, output, sizes};
	return ptos_native_vdi(&block);
}

static int32_t disable_clip(linea *p)
{
	int16_t disabled = 0;
	return call(p, VDI_CLIP, 1, 0, &disabled, NULL);
}

static int32_t pixel(linea *p, uint32_t table, int writing)
{
	uint32_t ptsin = m68k_read_memory_32(table + 12);
	uint32_t intin = m68k_read_memory_32(table + 8);
	if (!guest_range(ptsin, 4, 0) || (writing && !guest_range(intin, 2, 0))) return PTOS_EIMBA;
	int16_t x = m68k_read_memory_16(ptsin), y = m68k_read_memory_16(ptsin + 2);
	uint32_t rgb[16] = {0};
	if (writing) {
		uint16_t value = m68k_read_memory_16(intin);
		unsigned r = value >> 11, g = (value >> 5) & 63, b = value & 31;
		rgb[0] = ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
	}
	paratos_vdi_fdb screen = {0}, bitmap = {.address = rgb, .width = 1, .height = 1,
		.stride = 1, .planes = 32};
	paratos_vdi_control control = {.code = VDI_COPY, .handle = p->handle, .nintin = 1, .nptsin = 4,
		.args.raster = {writing ? &bitmap : &screen, writing ? &screen : &bitmap}};
	int16_t mode = 3; /* S_ONLY */
	int16_t points[8] = {0};
	unsigned screen_offset = writing ? 4 : 0;
	points[screen_offset] = points[screen_offset + 2] = x;
	points[screen_offset + 1] = points[screen_offset + 3] = y;
	paratos_vdi_pb block = {&control, &mode, points, NULL, NULL};
	int32_t result = disable_clip(p);
	if (result >= 0) result = ptos_native_vdi(&block);
	if (result < 0 || writing) return result;
	return ((rgb[0] >> 8) & 0xf800) | ((rgb[0] >> 5) & 0x7e0) | ((rgb[0] >> 3) & 31);
}

static int32_t draw(linea *p, uint32_t table, uint16_t opcode)
{
	int16_t clip[4], points[4];
	for (unsigned i = 0; i < 4; i++) {
		clip[i] = m68k_read_memory_16(table + LA_XMINCL + 2 * i);
		points[i] = m68k_read_memory_16(table + LA_X1 + 2 * i);
	}
	static const int16_t pens[16] = {0,2,3,6,4,7,5,8,9,10,11,14,12,15,13,1};
	unsigned index = 0;
	for (unsigned i = 0; i < 4; i++)
		index |= (m68k_read_memory_16(table + LA_COLBIT + 2 * i) != 0) << i;
	int16_t pen = pens[index];
	int16_t mode = m68k_read_memory_16(table + LA_WMODE) + 1;
	/* VDI polylines do not expose Line-A's pattern phase or control
	 * over the final XOR pixel. Only issue calls VDI can reproduce. */
	if (opcode == 0xa003 &&
		(m68k_read_memory_16(table + LA_LNMASK) != UINT16_MAX ||
		 (mode == 3 && !m68k_read_memory_16(table + LA_LSTLIN))))
		return PTOS_ENOSYS;
	int16_t enabled = m68k_read_memory_16(table + LA_CLIP) != 0;
	/* Native Line-A treats reversed clips as empty. VDI sorts them. */
	if (enabled && (clip[0] > clip[2] || clip[1] > clip[3])) return 0;
	int32_t result = call(p, VDI_CLIP, 1, enabled ? 2 : 0, &enabled, clip);
	if (result >= 0) result = call(p, VDI_WRITE_MODE, 1, 0, &mode, NULL);
	if (result < 0) return result;
	if (opcode == 0xa003) {
		int16_t style = 1;
		result = call(p, VDI_LINE_COLOR, 1, 0, &pen, NULL);
		if (result >= 0) result = call(p, VDI_LINE_TYPE, 1, 0, &style, NULL);
		return result < 0 ? result : call(p, VDI_POLYLINE, 0, 2, NULL, points);
	}
	if (m68k_read_memory_16(table + LA_MFILL)) return PTOS_ENOSYS;
	uint32_t pattern = m68k_read_memory_32(table + LA_PATPTR);
	if (pattern) {
		uint32_t rows = m68k_read_memory_16(table + LA_PATMSK) + 1u;
		if (!guest_range(pattern, 2 * rows, 0)) return PTOS_EIMBA;
		for (uint32_t i = 0; i < rows; i++)
			if (m68k_read_memory_16(pattern + 2 * i) != UINT16_MAX)
				return PTOS_ENOSYS;
	}
	if (opcode == 0xa004) points[3] = points[1];
	int16_t solid = 1;
	result = call(p, VDI_FILL_INTERIOR, 1, 0, &solid, NULL);
	if (result >= 0) result = call(p, VDI_FILL_COLOR, 1, 0, &pen, NULL);
	return result < 0 ? result : call(p, VDI_RECTANGLE, 0, 2, NULL, points);
}

static int32_t copy_raster(linea *p, uint32_t table)
{
	uint32_t guest_control = m68k_read_memory_32(table + 4);
	if (!guest_range(guest_control, 22, 0)) return PTOS_EIMBA;
	uint32_t source = m68k_read_memory_32(guest_control + 14);
	uint32_t destination = m68k_read_memory_32(guest_control + 18);
	uint32_t input = m68k_read_memory_32(table + 8);
	int transparent = m68k_read_memory_16(table + LA_COPYTRAN) != 0;
	if (!guest_range(input, transparent ? 6 : 2, 0)) return PTOS_EIMBA;
	uint16_t mode = m68k_read_memory_16(input) & ~16u;
	uint16_t foreground = transparent ? m68k_read_memory_16(input + 2) : 0;
	uint16_t background = transparent ? m68k_read_memory_16(input + 4) : 0;
	uint32_t pb = p->base + LA_PB, control = p->base + LA_RASTER_CONTROL;
	uint32_t raster_input = p->base + LA_RASTER_INPUT;
	m68k_write_memory_32(pb, control);
	m68k_write_memory_32(pb + 4, raster_input);
	m68k_write_memory_16(raster_input, mode);
	m68k_write_memory_16(raster_input + 2, foreground);
	m68k_write_memory_16(raster_input + 4, background);
	m68k_write_memory_32(pb + 8, m68k_read_memory_32(table + 12));
	m68k_write_memory_32(pb + 12, 0);
	m68k_write_memory_32(pb + 16, 0);
	const uint16_t words[7] = {transparent ? VDI_TRANSPARENT : VDI_COPY,
		4, 0, transparent ? 3 : 1, 0, 0, p->handle};
	for (unsigned i = 0; i < 7; i++) m68k_write_memory_16(control + 2 * i, words[i]);
	m68k_write_memory_32(control + 14, source);
	m68k_write_memory_32(control + 18, destination);
	static const paratos_vdi_host host = {guest_range, ptos_native_vdi};
	int32_t result = disable_clip(p);
	return result < 0 ? result : paratos_vdi_marshal(pb, &host);
}

void ptos_linea(uint16_t opcode)
{
	linea *p = find_instance();
	int32_t result = PTOS_ENOSYS;
	if (opcode == 0xa000) {
		result = init_linea(&p);
		if (!result) {
			/* Programs may initialize before AES has a rendering target.
			 * Use its geometry immediately when available and retry on draw. */
			result = open_workstation(p);
			if (result == PTOS_ERANGE) {
				m68k_set_reg(M68K_REG_D0, (uint32_t)result);
				return;
			}
			uint32_t table = p->base + LA_TABLE;
			m68k_set_reg(M68K_REG_D0, table);
			m68k_set_reg(M68K_REG_A0, table);
			m68k_set_reg(M68K_REG_A1, p->base + LA_FONTS);
			m68k_set_reg(M68K_REG_A2, p->base + LA_ENTRIES);
			return;
		}
	} else if (p && ((opcode >= 0xa001 && opcode <= 0xa005) ||
		opcode == 0xa009 || opcode == 0xa00a || opcode == 0xa00e)) {
		result = open_workstation(p);
		if (!result) {
			uint32_t table = p->base + LA_TABLE;
			if (opcode == 0xa001 || opcode == 0xa002)
				result = pixel(p, table, opcode == 0xa001);
			else if (opcode <= 0xa005)
				result = draw(p, table, opcode);
			else if (opcode == 0xa00e)
				result = copy_raster(p, table);
			else if (opcode == 0xa00a)
				result = call(p, VDI_HIDE_CURSOR, 0, 0, NULL, NULL);
			else {
				uint32_t intin = m68k_read_memory_32(table + 8);
				if (!guest_range(intin, 2, 0)) result = PTOS_EIMBA;
				else {
					int16_t reset = m68k_read_memory_16(intin);
					result = call(p, VDI_SHOW_CURSOR, 1, 0, &reset, NULL);
				}
			}
			if (result >= 0 && opcode != 0xa002) return;
		}
	}
	m68k_set_reg(M68K_REG_D0, (uint32_t)result);
}

void ptos_linea_drop(uint32_t owner)
{
	for (linea **at = &instances; *at;) {
		linea *p = *at;
		if (owner != p->owner) { at = &p->next; continue; }
		if (p->handle) (void)call(p, VDI_CLOSE, 0, 0, NULL, NULL);
		*at = p->next;
		free(p);
	}
}
