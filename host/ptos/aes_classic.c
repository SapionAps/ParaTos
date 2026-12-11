#include <stddef.h>
#include <stdint.h>

#include "aes_classic.h"
#include "aesopcodes.h"
#include "guest.h"
#include "host.h"
#include "libaes_classic.h"
#include "libvdi_display.h"
#include "memory.h"

enum {
	AESPB_CONTROL = 0,
	AESPB_GLOBAL = 4,
	AESPB_INTIN = 8,
	AESPB_INTOUT = 12,
	AESPB_ADDRIN = 16,
	AESPB_ADDROUT = 20,
	AESPB_BYTES = 24,
	AESGLOBAL_BYTES = 30,
};

static void *write_span(void *context, uint32_t address, uint32_t length)
{
	(void)context;
	if (!ptos_guest_range(address, length))
		return NULL;
	return (void *)(uintptr_t)address;
}

static const void *read_span(void *context, uint32_t address, uint32_t length)
{
	return write_span(context, address, length);
}

static int word_span(uint32_t address, uint32_t length)
{
	return !(address & 1) && ptos_guest_range(address, length);
}

int ptos_aes_classic_tree(uint32_t pb, int32_t *status)
{
	if (!word_span(pb, AESPB_BYTES))
		return 0;
	uint32_t control = m68k_read_memory_32(pb + AESPB_CONTROL);
	if (!word_span(control, 10))
		return 0;
	uint16_t opcode = m68k_read_memory_16(control);
	unsigned input_count, output_count = 1;
	int layout = 0;
	switch (opcode) {
	case OBJC_ADD:
	case OBJC_ORDER:
	case MENU_ICHECK:
	case MENU_IENABLE: input_count = 2; break;
	case OBJC_DELETE: input_count = 1; break;
	case OBJC_OFFSET: input_count = 1; output_count = 3; break;
	case OBJC_FIND: input_count = 4; break;
	case OBJC_CHANGE: input_count = 8; break;
	case RSRC_OBFIX: input_count = 1; layout = 1; break;
	case FORM_CENTER: input_count = 0; output_count = 5; layout = 1; break;
	default: return 0;
	}

	*status = PTOS_EIMBA;
	uint32_t global = m68k_read_memory_32(pb + AESPB_GLOBAL);
	uint32_t intin = m68k_read_memory_32(pb + AESPB_INTIN);
	uint32_t intout = m68k_read_memory_32(pb + AESPB_INTOUT);
	uint32_t addrin = m68k_read_memory_32(pb + AESPB_ADDRIN);
	uint32_t addrout = m68k_read_memory_32(pb + AESPB_ADDROUT);
	unsigned inputs = m68k_read_memory_16(control + 2);
	unsigned outputs = m68k_read_memory_16(control + 4);
	unsigned addresses = m68k_read_memory_16(control + 6);
	if (inputs < input_count || inputs > 16 || outputs < output_count || outputs > 7 ||
	    addresses < 1 || addresses > 3 || m68k_read_memory_16(control + 8)) {
		*status = PTOS_ENOSYS;
		return 1;
	}
	if (!word_span(global, AESGLOBAL_BYTES) || (inputs ? !word_span(intin, inputs * 2) : (intin & 1)) ||
	    !word_span(intout, outputs * 2) || !word_span(addrin, addresses * 4) ||
	    (addrout & 1))
		return 1;

	int16_t input[8] = {0};
	int16_t output[7] = {0};
	for (unsigned i = 0; i < input_count; ++i)
		input[i] = (int16_t)m68k_read_memory_16(intin + i * 2);
	if ((opcode == MENU_IENABLE && ((uint16_t)input[0] & 0x8000)) ||
	    (opcode == OBJC_CHANGE && input[7]))
		return 0;
	uint32_t tree = m68k_read_memory_32(addrin);
	if (layout) {
		VDI_DISPLAY_METRICS display;
		if (!vdi_display_metrics(&display)) {
			const libaes_classic_metrics metrics = {
				display.width, display.height, display.cell_width, display.cell_height,
			};
			mt_objc_layout_68k(tree, opcode, input[0], output, &metrics,
			                   read_span, write_span, NULL);
		}
	} else if (!mt_objc_tree_68k(tree, opcode, input, output, read_span, write_span, NULL)) {
		return 1;
	}
	for (unsigned i = 0; i < outputs; ++i)
		m68k_write_memory_16(intout + i * 2, (uint16_t)output[i]);
	*status = 0;
	return 1;
}
