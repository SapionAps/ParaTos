#pragma once

#include <stdint.h>

void *ptos_aes_span(uint64_t address, uint32_t length, int writing);
int32_t ptos_aes_vdi_call(unsigned service, unsigned operation, const uint64_t args[6]);
int32_t ptos_aes_surface_fd(uint64_t fd);
void ptos_aes_vdi_drop(uint32_t image);
int32_t ptos_aes_vdi_open_guest(void *block);
void ptos_aes_host_drop(uint32_t image);
int ptos_aes_host_private_fd(int16_t fd);
int ptos_aes_vdi_private_fd(int16_t fd);
