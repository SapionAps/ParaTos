#pragma once

#include <stdint.h>
#include "../../guest/aes/image.h"

#ifdef PARATOS_GUEST_AES
int32_t ptos_aes_image_load(void);
void ptos_aes_image_unload(void);
int ptos_aes_image_access(uint32_t address, uint32_t length, int writing);
uint32_t ptos_aes_stack_bytes(uint32_t address);
int32_t ptos_aes_reserve_supervisor(uint32_t sp, uint32_t *reserved);
void ptos_aes_finish_supervisor(uint32_t reserved, uint32_t owner);
void ptos_aes_stack_check(void);
void ptos_aes_instruction(void);
void ptos_aes_instruction_end(void);
int ptos_aes_redirect(void);
int ptos_aes_return(void);
int ptos_aes_host_pc(void);
void ptos_aes_host_trap(void);
void ptos_aes_drop(uint32_t image);
void ptos_aes_select(uint32_t image);
#define PTOS_GUEST_HEAP_END AES_IMAGE_BASE
#else
#define PTOS_GUEST_HEAP_END PTOS_RAM_END
#endif

#if defined(PARATOS_GUEST_AES) || defined(PARATOS_NATIVE_AES)
const char *ptos_aes_launch_command(uint32_t image, uint32_t *environment_bytes, uint32_t *accessory);
void ptos_aes_set_launch_role(uint32_t image, uint32_t accessory);
#endif
