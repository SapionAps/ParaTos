#pragma once

#include <stdint.h>

/* Returns nonzero when the classic call was handled. */
int ptos_aes_classic_tree(uint32_t pb, int32_t *status);

#ifdef PARATOS_NATIVE_AES
void ptos_aes_classic_drop(uint32_t image);
int16_t ptos_aes_classic_workstation(void);
#endif
