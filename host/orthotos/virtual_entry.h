#pragma once

#define ORTHO_STUB_BYTES 128
#define VIRTUAL_REGION_BYTES 65536

#ifndef __ASSEMBLER__
#include <stdint.h>

/* Laid out by movem, MOVE CCR and the kernel's synthetic return slot. */
struct __attribute__((packed, aligned(2))) virtual_entry {
	uint32_t regs[15];
	uint16_t ccr;
	uint32_t pc;
};
#endif
