#pragma once

#include <stdbool.h>
#include <stdint.h>

/* The hardware-free guest exposes an idle keyboard ACIA to supervisor probes. */
static inline bool guest_ikbd_read(uint32_t address, unsigned int width, uint32_t *value)
{
	if (width != 1 || (address != 0xfffffc00u && address != 0xfffffc02u)) return false;
	*value = address == 0xfffffc00u ? 2 : 0;
	return true;
}

static inline bool guest_ikbd_write(uint32_t address, unsigned int width, uint8_t value)
{
	if (width != 1 || address != 0xfffffc02u) return false;
	switch (value) {
	case 0x08: /* Relative mouse mode */
	case 0x11: /* Resume output */
	case 0x12: /* Disable mouse */
	case 0x13: /* Pause output */
	case 0x14: /* Joystick event mode */
	case 0x1a: /* Disable joysticks */
		return true;
	default:
		return false;
	}
}
