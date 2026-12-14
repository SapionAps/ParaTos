#pragma once

#include <stdint.h>
#include "native_fd_abi.h"

enum { GEMDOS_TRAP = 1, GEM_TRAP = 2, LINE_A = 10, LINE_F = 11, BIOS_TRAP = 13, XBIOS_TRAP = 14 };
enum { TRAP_FRAME_WORDS = 16 };

/* Packed m68k stack sizes include the opcode word. Unknown extensions may
 * be forwarded only if the entire host frame is readable. */
static inline unsigned int trap_words(unsigned int trap, uint16_t opcode)
{
	static const uint8_t gemdos[] = {
		[0x00] = 1, 1, 2, 1, 2, 2, 2, 1, 1, 3, 3, 1,
		[0x0e] = 2,
		[0x10] = 1, 1, 1, 1, 5, 3, 11, 3,
		[0x19] = 1, 3, [0x20] = 3,
		[0x2a] = 1, 2, 1, 2, [0x2f] = 1, 1, 4,
		[0x36] = 4,
		[0x39] = 3, 3, 3, 4, 4, 2, 6, 6, 3, 5, 5, 4, 2, 3, 4, 3, 3, 6, 8, 2,
		[0x4e] = 4, 1, [0x56] = 6, 5, [0x5c] = 7,
		[0xff] = 1,
		[0x100] = 3, 4, 3, 2, 5, 2, 2, 3, 5, 1, 2, 1, 1, 1, 3, 1,
		[0x110] = 2, 3, 4, 1, 1, 2, 3, 3, 3, 2, 1, 1, 4, 8, 3, 4,
		[0x120] = 3, 1, 2, 1, 4, 6, 4, 3, 4, 6, 3, 3, 6, 5, 5, 6,
		[0x130] = 6, 5, 4, 2, 6, 3, 3, 6, 1, 1, 5, 5, 3, 3, 3, 5,
		[0x140] = 7, 8, 10, 2, 2, 1, 2, 4, 4, 10, 3, 6, 9, 8, 3, 3,
		[0x150] = 1, 3, 6, 5, 6, 5, 5, 5, 3, 4, 7, 6, 6, 4, 13,
		[0x160] = 7, 9, 6, 6, 6, 4, 6, 6, 12, 12, 10, 10, 6, 6, 4,
		[0x17c] = 7, 6, 13, 5,
		[0x190] = 5, 5, 2, 8, 9, 5, 7, 6,
		[0x198] = 9, [0x19a] = 1,
		[0x1a3] = 3,
#define FILE_WORDS(op, legacy, shape, words) [op] = words,
		GEMDOS_NATIVE_FILE_OPS(FILE_WORDS)
#undef FILE_WORDS
		[0x1b0] = 7, 9, 7, 7, 7, 5, 7, 7, 13, 13, 11, 11, 7, 7, 5
	};
	static const uint8_t bios[] = {3, 2, 2, 3, 7, 4, 1, 2, 2, 2, 1, 2};
	static const uint8_t xbios[] = {
		[0x00] = 6, 2, 1, 1, 1, 6, 3, 3, 10, 10, 13,
		[0x0c] = 4, 4, 2, 7,
		[0x10] = 7, 1, 7, 10, 1, 3, 3, 1, 1, 4, 2, 2, 3, 2, 2, 6,
		[0x20] = 3, 2, 1, 3, 3, 1, 3, 1,
		[0x29] = 3, 7, 7, 2, [0x2e] = 6, 3,
		[0x40] = 2, [0x50] = 2, 1, 2, 3, 5, 5, 2, 2
	};
	unsigned int words = 0;
	if (trap == GEMDOS_TRAP && opcode < sizeof(gemdos)) words = gemdos[opcode];
	if (trap == BIOS_TRAP && opcode < sizeof(bios)) words = bios[opcode];
	if (trap == XBIOS_TRAP && opcode < sizeof(xbios)) words = xbios[opcode];
	return words ? words : TRAP_FRAME_WORDS;
}
