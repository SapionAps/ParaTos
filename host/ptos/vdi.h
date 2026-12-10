#pragma once
#include "../../vdi/vdi.h"

int32_t ptos_vdi(uint32_t parameter_block);
void ptos_vdi_drop(uint32_t owner);
void ptos_vdi_cleanup(void);
int32_t ptos_native_vdi(paratos_vdi_pb *block);

#ifdef PARATOS_GUEST_AES
int ptos_vdi_owns(int16_t handle, int16_t close_code);
int32_t ptos_vdi_adopt(int16_t handle, int16_t close_code);
#endif

#ifdef PARATOS_PTOS_VDI
#define PTOS_LINEA_BYTES 2804u
uint32_t ptos_linea_storage(uint32_t image);
int32_t ptos_native_vdi_open_linea(int16_t *handle, uint32_t *width,
	uint32_t *height, uint32_t *stride);
void ptos_linea(uint16_t opcode);
void ptos_linea_drop(uint32_t owner);
#endif
