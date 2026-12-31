#pragma once

#include <stdint.h>

void test_socket_marshalling(void);
int socket_test_native(uint16_t fn, intptr_t a, intptr_t b, intptr_t c,
	intptr_t d, intptr_t e, intptr_t f, int32_t *result);
