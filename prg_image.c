#include "prg_image.h"

static uint32_t be32(const unsigned char *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

int prg_decode(const unsigned char h[PRG_HEADER_SIZE], struct prg_image *image)
{
	if (h[0] != 0x60 || h[1] != 0x1a) return PRG_BAD_FORMAT;
	image->text = be32(h + 2);
	image->data = be32(h + 6);
	image->bss = be32(h + 10);
	image->symbols = be32(h + 14);
	image->flags = be32(h + 22);
	image->absolute = h[26] || h[27];
	if (image->text < 2 || image->text > INT32_MAX - PRG_HEADER_SIZE ||
		image->data > INT32_MAX - PRG_HEADER_SIZE - image->text ||
		image->bss > INT32_MAX - image->text - image->data ||
		image->symbols > INT32_MAX - PRG_HEADER_SIZE - image->text - image->data)
		return PRG_BAD_FORMAT;
	return 0;
}

int32_t prg_relocate(unsigned char *bytes, uint32_t size, uint32_t base,
	int32_t fd, prg_read_fn read_exact)
{
	unsigned char first[4];
	int32_t rc = read_exact(fd, first, sizeof(first));
	if (rc < 0) return rc;
	uint32_t offset = be32(first);
	if (!offset) return 0;
	for (;;) {
		if ((offset & 1) || size < 4 || offset > size - 4) return PRG_BAD_FORMAT;
		unsigned char *p = bytes + offset;
		uint32_t value = be32(p) + base;
		p[0] = value >> 24;
		p[1] = value >> 16;
		p[2] = value >> 8;
		p[3] = value;
		unsigned char delta;
		do {
			rc = read_exact(fd, &delta, 1);
			if (rc < 0 || !delta) return rc;
			uint32_t step = delta == 1 ? 254 : delta;
			if (step > size - offset) return PRG_BAD_FORMAT;
			offset += step;
		} while (delta == 1);
	}
}
