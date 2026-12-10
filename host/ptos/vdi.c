#include <stdlib.h>
#include "host.h"
#include "guest.h"
#include "vdi.h"
#include "memory.h"
#ifdef PARATOS_TRACE_VDI
#include <stdio.h>
#include "m68k.h"
#endif
#ifdef PARATOS_GUEST_AES
#include "aes_host.h"
#endif

typedef struct workstation {
	struct workstation *next;
	uint32_t owner;
	int16_t handle, close_code;
} workstation;
static workstation *workstations;

static int guest_range(uint32_t address, uint32_t bytes, int writing)
{
#ifdef PARATOS_GUEST_AES
	return ptos_aes_span(address, bytes, writing) != NULL;
#else
	(void)writing;
	return ptos_guest_range(address, bytes);
#endif
}

static int32_t close_workstation(int16_t handle, int16_t code)
{
	paratos_vdi_control control = {.code = code, .handle = handle};
	paratos_vdi_pb block = {.control = &control};
	int32_t result = ptos_native_vdi(&block);
	return result == PTOS_EIHNDL ? 0 : result; /* Already closed natively. */
}

#ifdef PARATOS_GUEST_AES
int ptos_vdi_owns(int16_t handle, int16_t close_code)
{
	for (workstation *p = workstations; p; p = p->next)
		if (p->owner == ptos_process && p->handle == handle)
			return !close_code || p->close_code == close_code;
	return 0;
}

int32_t ptos_vdi_adopt(int16_t handle, int16_t close_code)
{
	if (handle <= 0) return PTOS_ENSMEM;
	workstation *p = malloc(sizeof(*p));
	if (!p) {
		close_workstation(handle, close_code);
		return PTOS_ENSMEM;
	}
	*p = (workstation){workstations, ptos_process, handle, close_code};
	workstations = p;
	return handle;
}
#endif

static int32_t invoke(paratos_vdi_pb *block)
{
	paratos_vdi_control *c = block->control;
	ptos_vdi_drop(0); /* Retry failed cleanup without touching live guests. */
	if (c->code == VDI_OPEN)
	{
		workstation *p = calloc(1, sizeof(*p));
		if (!p) return PTOS_ENSMEM;
		int32_t result = ptos_native_vdi(block);
		if (result < 0) { free(p); return result; }
		p->handle = c->handle;
		p->close_code = VDI_CLOSE;
		p->owner = ptos_process;
		p->next = workstations; workstations = p;
		if (c->handle <= 0 || c->nintout < 0 || c->nintout > 45 || c->nptsout < 0 || c->nptsout > 6)
		{
			p->owner = 0;
			ptos_vdi_drop(0);
			return PTOS_EINVAL;
		}
		return result;
	}
	for (workstation **at = &workstations; *at; at = &(*at)->next)
	{
		workstation *p = *at;
		if (p->owner != ptos_process || p->handle != c->handle) continue;
		int closing = c->code == 2 || c->code == VDI_CLOSE;
		if (closing && c->code != p->close_code) return PTOS_EIHNDL;
		int32_t result = ptos_native_vdi(block);
		if ((result >= 0 && closing) || result == PTOS_EIHNDL)
		{
			*at = p->next; free(p);
		}
		return result;
	}
	return PTOS_EIHNDL;
}

int32_t ptos_vdi(uint32_t parameter_block)
{
	static const paratos_vdi_host host = {guest_range, invoke};
#ifdef PARATOS_TRACE_VDI
	uint32_t control = 0;
	if (!(parameter_block & 1) && guest_range(parameter_block,20,0))
		control = m68k_read_memory_32(parameter_block);
	int opcode = -1, subcode = 0, handle = 0;
	if (!(control & 1) && guest_range(control,24,0)) {
		opcode = m68k_read_memory_16(control);
		subcode = m68k_read_memory_16(control+10);
		handle = m68k_read_memory_16(control+12);
	}
	int32_t result = paratos_vdi_marshal(parameter_block, &host);
	if (result < 0 || (opcode != VDI_QUERY_MOUSE && opcode != VDI_QUERY_KEY_STATE))
		fprintf(stderr,"GUEST-VDI pc=%08lx op=%d sub=%d h=%d result=%ld\r\n",
			(unsigned long)m68k_get_reg(NULL,M68K_REG_PC),opcode,subcode,handle,(long)result);
	return result;
#else
	return paratos_vdi_marshal(parameter_block,&host);
#endif
}

void ptos_vdi_drop(uint32_t owner)
{
#ifdef PARATOS_PTOS_VDI
	if (owner) ptos_linea_drop(owner);
#endif
	for (workstation **at = &workstations; *at; )
	{
		workstation *p = *at;
		if (p->owner != owner) { at = &p->next; continue; }
		if (p->handle > 0 && close_workstation(p->handle, p->close_code) < 0)
		{
			p->owner = 0; at = &p->next; continue;
		}
		*at = p->next; free(p);
	}
}

void ptos_vdi_cleanup(void)
{
	for (workstation *p = workstations; p; p = p->next) p->owner = 0;
	ptos_vdi_drop(0);
}
