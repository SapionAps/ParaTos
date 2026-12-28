#pragma once

#include <stdint.h>

enum { AES_TRAP = 200 };

#ifdef PARATOS_NATIVE_AES
/* Returns nonzero when the classic call was handled. */
int ptos_aes_classic_dispatch(uint32_t pb, int32_t *status);
const char *ptos_aes_launch_command(uint32_t image, uint32_t *environment_bytes, uint32_t *accessory);
void ptos_aes_set_launch_role(uint32_t image, uint32_t accessory);
void ptos_aes_classic_drop(uint32_t image);
void ptos_aes_classic_abandon(void *owner);
int ptos_aes_classic_has_clients(void);
int16_t ptos_aes_classic_workstation(void);
int32_t ptos_aes_classic_next_fd(int32_t after);
#endif
