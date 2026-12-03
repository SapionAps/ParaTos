#pragma once
#include <stdint.h>

enum { PRG_HEADER_SIZE = 28, PRG_BAD_FORMAT = -66 };

struct prg_image {
	uint32_t text, data, bss, symbols, flags;
	int absolute;
};

int prg_decode(const unsigned char header[PRG_HEADER_SIZE], struct prg_image *image);
typedef int32_t (*prg_read_fn)(int32_t fd, void *buffer, uint32_t size);
/* The reader is positioned after the symbol table. Only TEXT/DATA may be fixed. */
int32_t prg_relocate(unsigned char *bytes, uint32_t size, uint32_t text_address,
	int32_t fd, prg_read_fn read_exact);
