#pragma once

#define TOS_XBIOS_KEYTBL 0x10

#ifndef __ASSEMBLER__
#include <stdint.h>

enum { TOS_KEYTBL_COUNT = 3, TOS_KEYTBL_SIZE = 128 };
extern const uint8_t *const tos_default_keytbl[TOS_KEYTBL_COUNT];

uint32_t guest_keytbl(void);
#endif
