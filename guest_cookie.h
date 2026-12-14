#pragma once

#include <stdbool.h>
#include <stdint.h>

#define GUEST_COOKIE_JAR 0x5a0u

/* S_GETCOOKIE accepts a tag, a one-based slot index, or zero for capacity. */
static inline bool guest_cookie_lookup(bool (*read_long)(const void *, uint32_t, uint32_t *),
	const void *context, uint32_t selector, uint32_t *value)
{
	uint32_t jar;
	if (!read_long(context, GUEST_COOKIE_JAR, &jar) || !jar) return false;
	for (uint32_t i = 0, at = jar; i < 4096 && at <= UINT32_MAX - 8; i++, at += 8) {
		uint32_t tag;
		if (!read_long(context, at, &tag)) return false;
		if (selector > 0xffff && tag == selector)
			return read_long(context, at + 4, value);
		if (!tag) {
			uint32_t capacity;
			if (selector > 4096 || !read_long(context, at + 4, &capacity) || selector > capacity)
				return false;
			if (selector)
				return jar <= UINT32_MAX - (selector - 1) * 8 &&
					read_long(context, jar + (selector - 1) * 8, value);
			*value = capacity;
			return true;
		}
	}
	return false;
}
