#include <stdlib.h>
#include <string.h>

#include "aes_image.h"
#include "aes_host.h"
#include "host.h"
#include "native.h"
#include "guest.h"
#include "mman.h"
#include "m68k.h"

extern const uint8_t paratos_aes_image_start[], paratos_aes_image_end[];

static uint32_t entry, text_end, readonly_end, state_size, mapped_size;
static struct aes_state {
	struct aes_state *next;
	uint32_t owner;
	uint8_t contents[];
} *states, *active;

static uint32_t word(unsigned index)
{
	const uint8_t *p = paratos_aes_image_start + index * 4;
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void reset_state(void)
{
	uint8_t *destination = (uint8_t *)(uintptr_t)readonly_end;
	uint32_t offset = readonly_end - AES_IMAGE_BASE;
	uint32_t data = word(6) - readonly_end;
	memcpy(destination, paratos_aes_image_start + offset, data);
	memset(destination + data, 0, state_size - data);
}

int32_t ptos_aes_image_load(void)
{
	size_t bytes = (uintptr_t)paratos_aes_image_end - (uintptr_t)paratos_aes_image_start;
	if (bytes < AES_IMAGE_HEADER_BYTES || bytes > AES_IMAGE_LIMIT - AES_IMAGE_BASE)
		return PTOS_EPLFMT;
	uint32_t begin = word(2), start = word(3), code_end = word(4);
	uint32_t read_end = word(5), data_end = word(6), bss = word(7), end = word(8);
	if (word(0) != AES_IMAGE_MAGIC || word(1) != AES_IMAGE_VERSION || word(9) ||
		begin != AES_IMAGE_BASE || start < begin + AES_IMAGE_HEADER_BYTES ||
		(start & 1) || start >= code_end || code_end > read_end ||
		(read_end & (AES_IMAGE_PAGE - 1)) || read_end > data_end ||
		data_end > bss || bss > end || end > AES_IMAGE_LIMIT || data_end - begin != bytes)
		return PTOS_EPLFMT;
	uint32_t length = (end - begin + AES_IMAGE_PAGE - 1) & ~(AES_IMAGE_PAGE - 1);
	int32_t r = ptos_map(begin,length);
	if (r < 0) return r;
	if ((uint32_t)r != begin) {
		ptos_unmap(r,length);
		return PTOS_EIMBA;
	}
	memcpy((void *)(uintptr_t)begin,paratos_aes_image_start,bytes);
	r = ptos_call(GEMDOS_MPROT,begin,read_end - begin,PROT_READ,0);
	if (r < 0) {
		ptos_unmap(begin,length);
		return r;
	}
	entry = start;
	text_end = code_end;
	readonly_end = read_end;
	state_size = end - read_end;
	mapped_size = length;
	return 0;
}

void ptos_aes_image_unload(void)
{
	while (states) {
		struct aes_state *next = states->next;
		ptos_aes_host_drop(states->owner);
		ptos_aes_vdi_drop(states->owner);
		free(states);
		states = next;
	}
	active = NULL;
	if (mapped_size) ptos_unmap(AES_IMAGE_BASE,mapped_size);
	mapped_size = 0;
	entry = 0;
}

int ptos_aes_image_access(uint32_t address, uint32_t length, int writing)
{
	uint32_t low = writing ? readonly_end : AES_IMAGE_BASE;
	uint32_t end = readonly_end + state_size;
	return mapped_size && address >= low && address < end && length <= end - address;
}

void ptos_aes_select(uint32_t image)
{
	if (!entry || (active && active->owner == image)) return;
	if (active) memcpy(active->contents,(void *)(uintptr_t)readonly_end,state_size);
	active = NULL;
	for (struct aes_state *s = states; s; s = s->next)
		if (s->owner == image) { active = s; break; }
	if (active) memcpy((void *)(uintptr_t)readonly_end,active->contents,state_size);
	else reset_state();
}

int ptos_aes_redirect(void)
{
	if (!entry) return 0;
	ptos_aes_select(ptos_process);
	if (!active) {
		active = malloc(sizeof(*active) + state_size);
		if (!active) {
			m68k_set_reg(M68K_REG_D0,PTOS_ENSMEM);
			return 1;
		}
		active->owner = ptos_process;
		active->next = states;
		states = active;
	}
	m68k_set_reg(M68K_REG_A2,m68k_get_reg(NULL,M68K_REG_PC));
	m68k_set_reg(M68K_REG_PC,entry);
	return 1;
}

int ptos_aes_host_pc(void)
{
	uint32_t pc = m68k_get_reg(NULL,M68K_REG_PPC);
	return entry && active && active->owner == ptos_process && pc >= entry && pc < text_end;
}

void ptos_aes_drop(uint32_t image)
{
	for (struct aes_state **p = &states; *p; p = &(*p)->next) {
		struct aes_state *s = *p;
		if (s->owner != image) continue;
		ptos_aes_host_drop(image);
		ptos_aes_vdi_drop(image);
		if (s == active) active = NULL;
		*p = s->next;
		free(s);
		break;
	}
}
