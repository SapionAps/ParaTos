#include "keytbl.h"
#include "m68k.h"

uint32_t guest_keytbl(void)
{
	/* Both emulator backends reserve the first 64 KiB outside the guest
	 * heap. Keep the table separate from the vectors and cookie jar. */
	const uint32_t base = 0xf000;
	uint32_t address = base + TOS_KEYTBL_COUNT * sizeof(uint32_t);
	for (unsigned int table = 0; table < TOS_KEYTBL_COUNT; ++table)
	{
		m68k_write_memory_32(base + table * sizeof(uint32_t), address);
		for (unsigned int scan = 0; scan < TOS_KEYTBL_SIZE; ++scan)
			m68k_write_memory_8(address++, tos_default_keytbl[table][scan]);
	}
	return base;
}
