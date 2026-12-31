#include <assert.h>
#include <string.h>

#include "guest.h"
#include "m68k.h"
#include "socket_contract.h"

enum { GUEST_FD = 17, RESULT_FLAG = 0x20000000, RIGHTS_FLAG = 0x10000000 };
static const uint32_t frame = PTOS_ALLOC_START + 0x100;
static const uint32_t address = PTOS_ALLOC_START + 0x200;
static const uint32_t length = PTOS_ALLOC_START + 0x300;
static const uint32_t header = PTOS_ALLOC_START + 0x400;
static const uint32_t vectors = PTOS_ALLOC_START + 0x500;
static const uint32_t payload = PTOS_ALLOC_START + 0x600;
static const uint32_t control = PTOS_ALLOC_START + 0x700;
static const uint8_t guest_ipv6[28] = {
	0, 10, 0xa1, 0xb2, 0x00, 0x03, 0x12, 0x34, 0xfe, 0x80,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5, 0x12, 0x34, 0x56, 0x78
};
static const uint8_t guest_ipv4[16] = {0, 2, 0x12, 0x34, 192, 0, 2, 5};
static const uint8_t guest_unix[] = {0, 1, '/', 'c', 't', 0};
static const uint32_t stats_counters[] = {0x01020304, 0x11223344, 0x55667788, 0x99aabbcc, 0};

static uint16_t expected_op;
static int32_t native_result;
static const uint8_t *expected_address;
static size_t expected_size;
static int32_t expected_capacity;
static unsigned native_calls;

typedef struct { void *base; int32_t length; } mock_iov;
typedef struct {
	void *name;
	int32_t namelen;
	mock_iov *iov;
	int32_t iovlen;
	int16_t *rights;
	int32_t rightslen, flags;
} mock_message;

static void native_address_bytes(uint8_t bytes[28])
{
	uint16_t family = expected_address[1];
	uint32_t scope = 0x12345678;

	memcpy(bytes, expected_address, expected_size);
	memcpy(bytes, &family, sizeof(family));
	if (family == 10) memcpy(bytes + 24, &scope, sizeof(scope));
}

static void native_name(void *value, int32_t *size)
{
	uint8_t bytes[28];
	assert(*size == 130);
	native_address_bytes(bytes);
	size_t copied = (size_t)*size < expected_size ? (size_t)*size : expected_size;
	memcpy(value, bytes, copied);
	*size = expected_size;
}

static void native_config(uint8_t *value, uint16_t command)
{
	uint16_t version, size, mtu = 1500, unit = 3;
	uint32_t id, flags = 5;
	memcpy(&version, value, sizeof(version));
	memcpy(&size, value + 2, sizeof(size));
	memcpy(&id, value + 4, sizeof(id));
	assert(version == 1 && size == 76 && id == 0x12345678);
	assert(value[32] == 192 && value[35] == 5 && value[44] == 0xfe && value[45] == 0x80);
	if (command == 0x4951) return;
	id++;
	memcpy(value + 4, &id, sizeof(id));
	memcpy(value + 8, &flags, sizeof(flags));
	memcpy(value + 12, &mtu, sizeof(mtu));
	memcpy(value + 14, &unit, sizeof(unit));
	value[60] = 0xfe;
	value[61] = 0x80;
}

int socket_test_native(uint16_t fn, intptr_t a, intptr_t b, intptr_t c,
	intptr_t d, intptr_t e, intptr_t f, int32_t *result)
{
	if (!expected_op) return 0;
	assert(fn == expected_op && a == GUEST_FD);
	native_calls++;
	*result = native_result;
	uint8_t bytes[28];
	mock_message msg;
	mock_iov iov[2];
	switch (fn)
	{
	case GEMDOS_OP_FBIND: case GEMDOS_OP_FCONNECT:
		assert((size_t)c == expected_size);
		native_address_bytes(bytes);
		assert(!memcmp((void *)b, bytes, expected_size));
		break;
	case GEMDOS_OP_FGETSOCKNAME: case GEMDOS_OP_FGETPEERNAME:
		native_name((void *)b, (int32_t *)c);
		break;
	case GEMDOS_OP_FSENDTO:
		assert(b == payload && c == 3 && d == 0x4000 && (size_t)f == expected_size);
		assert(!memcmp((void *)b, "abc", 3));
		native_address_bytes(bytes);
		assert(!memcmp((void *)e, bytes, expected_size));
		break;
	case GEMDOS_OP_FRECVFROM:
		assert(b == payload && c == 3 && d == 0x80);
		native_name((void *)e, (int32_t *)f);
		memcpy((void *)b, "xyz", 3);
		break;
	case GEMDOS_OP_FSENDMSG: case GEMDOS_OP_FRECVMSG:
		memcpy(&msg, (void *)b, sizeof(msg));
		assert(msg.iovlen == 2);
		memcpy(iov, msg.iov, sizeof(iov));
		assert(iov[0].base == (void *)(uintptr_t)payload && iov[0].length == 1);
		assert(iov[1].base == (void *)(uintptr_t)(payload + 1) && iov[1].length == 2);
		if (fn == GEMDOS_OP_FSENDMSG)
		{
			assert(c == 0 && msg.namelen == expected_capacity && !msg.rights && msg.rightslen == 0);
			native_address_bytes(bytes);
			assert(!memcmp(msg.name, bytes, expected_size));
			assert(!memcmp(iov[0].base, "a", 1) && !memcmp(iov[1].base, "bc", 2));
		}
		else
		{
			assert(c == (RIGHTS_FLAG | RESULT_FLAG) && msg.rights && msg.rightslen == 4);
			native_name(msg.name, &msg.namelen);
			memcpy(iov[0].base, "d", 1);
			memcpy(iov[1].base, "ef", 2);
			msg.rightslen = 0;
			msg.flags = 0x10;
			memcpy((void *)b, &msg, sizeof(msg));
		}
		break;
	case GEMDOS_OP_FSETSOCKOPT:
		assert(b == 41 && c == 26 && e == 4 && *(uint32_t *)d == 0x01020304);
		break;
	case GEMDOS_OP_FGETSOCKOPT:
		assert(b == 0xffff && c == 17 && *(int32_t *)e == 12);
		((uint32_t *)d)[0] = 0x01020304;
		((uint32_t *)d)[1] = 0x11223344;
		((uint32_t *)d)[2] = 0x55667788;
		break;
	case GEMDOS_OP_FCNTL:
		if (c >= 0x4950 && c <= 0x4952)
			native_config((uint8_t *)b, c);
		else if (c == 0x4953)
		{
			uint8_t *stats = (uint8_t *)b;
			uint16_t version, size;
			uint32_t id;
			memcpy(&version, stats, sizeof(version));
			memcpy(&size, stats + 2, sizeof(size));
			memcpy(&id, stats + 4, sizeof(id));
			assert(version == 1 && size == 28 && id == 0x12345679);
			memcpy(stats + 8, stats_counters, sizeof(stats_counters));
		}
		else
		{
			uint8_t *ifreq = (uint8_t *)b;
			assert(!strcmp((char *)ifreq, "vnet0"));
			uint16_t family;
			memcpy(&family, ifreq + 16, sizeof(family));
			if (c == 0x531d) memcpy(ifreq + 16, stats_counters, sizeof(stats_counters));
			else if (c == 0x5310) assert(family == 2 && !memcmp(ifreq + 18, guest_ipv4 + 2, 14));
			else
			{
				assert(c == 0x530f && family == 2);
				memcpy(ifreq + 18, guest_ipv4 + 2, 14);
			}
		}
		break;
	default:
		assert(0);
	}
	return 1;
}

static void socket_call(uint16_t fn, int32_t result, unsigned calls)
{
	unsigned before = native_calls;
	m68k_write_memory_16(frame, fn);
	m68k_write_memory_16(frame + 2, GUEST_FD);
	expected_op = fn;
	assert(ptos_guest_socket_call(fn, frame) == result);
	expected_op = 0;
	assert(native_calls - before == calls);
}

static void test_names(void)
{
	const uint8_t *const names[] = {guest_ipv4, guest_ipv6, guest_unix};
	const size_t lengths[] = {sizeof(guest_ipv4), sizeof(guest_ipv6), sizeof(guest_unix)};
	m68k_write_memory_32(frame + 4, address);
	for (size_t i = 0; i < sizeof(lengths) / sizeof(*lengths); i++)
	{
		expected_address = names[i];
		expected_size = lengths[i];
		memcpy((void *)(uintptr_t)address, expected_address, expected_size);
		m68k_write_memory_32(frame + 8, expected_size);
		socket_call(GEMDOS_OP_FBIND, 0, 1);
		socket_call(GEMDOS_OP_FCONNECT, 0, 1);
		m68k_write_memory_32(frame + 8, length);
		for (expected_capacity = 0; expected_capacity <= (int32_t)expected_size + 1; expected_capacity++)
		{
			memset((void *)(uintptr_t)address, 0xcc, 30);
			m68k_write_memory_32(length, expected_capacity);
			socket_call(GEMDOS_OP_FGETSOCKNAME, 0, 1);
			assert(m68k_read_memory_32(length) == expected_size);
			size_t copied = (size_t)expected_capacity < expected_size ? (size_t)expected_capacity : expected_size;
			assert(!memcmp((void *)(uintptr_t)address, expected_address, copied));
			assert(m68k_read_memory_8(address + copied) == 0xcc);
		}
	}
	expected_capacity = 1;
	m68k_write_memory_32(length, 1);
	m68k_write_memory_8(address, 0xcc);
	native_result = -307;
	socket_call(GEMDOS_OP_FGETPEERNAME, -307, 1);
	assert(m68k_read_memory_32(length) == 1 && m68k_read_memory_8(address) == 0xcc);
	native_result = 0;
	m68k_write_memory_32(length, UINT32_MAX);
	socket_call(GEMDOS_OP_FGETSOCKNAME, PTOS_EINVAL, 0);
}

static void test_datagrams(void)
{
	expected_address = guest_ipv6;
	expected_size = sizeof(guest_ipv6);
	memcpy((void *)(uintptr_t)address, guest_ipv6, sizeof(guest_ipv6));
	memcpy((void *)(uintptr_t)payload, "abc", 3);
	m68k_write_memory_32(frame + 4, payload);
	m68k_write_memory_32(frame + 8, 3);
	m68k_write_memory_32(frame + 12, 0x4000);
	m68k_write_memory_32(frame + 16, address);
	m68k_write_memory_32(frame + 20, sizeof(guest_ipv6));
	native_result = 3;
	socket_call(GEMDOS_OP_FSENDTO, 3, 1);
	m68k_write_memory_32(frame + 12, 0x80);
	m68k_write_memory_32(frame + 20, length);
	expected_capacity = 25;
	m68k_write_memory_32(length, expected_capacity);
	memset((void *)(uintptr_t)address, 0xcc, sizeof(guest_ipv6));
	socket_call(GEMDOS_OP_FRECVFROM, 3, 1);
	assert(!memcmp((void *)(uintptr_t)address, guest_ipv6, expected_capacity));
	assert(m68k_read_memory_8(address + expected_capacity) == 0xcc);
	assert(m68k_read_memory_32(length) == sizeof(guest_ipv6));
	assert(!memcmp((void *)(uintptr_t)payload, "xyz", 3));

	memcpy((void *)(uintptr_t)address, guest_ipv6, sizeof(guest_ipv6));
	memcpy((void *)(uintptr_t)payload, "abc", 3);
	expected_capacity = sizeof(guest_ipv6);
	m68k_write_memory_32(header, address);
	m68k_write_memory_32(header + 4, expected_capacity);
	m68k_write_memory_32(header + 8, vectors);
	m68k_write_memory_32(header + 12, 2);
	m68k_write_memory_32(header + 16, control);
	m68k_write_memory_32(header + 20, 4);
	m68k_write_memory_32(vectors, payload);
	m68k_write_memory_32(vectors + 4, 1);
	m68k_write_memory_32(vectors + 8, payload + 1);
	m68k_write_memory_32(vectors + 12, 2);
	m68k_write_memory_32(frame + 4, header);
	m68k_write_memory_32(frame + 8, 0);
	socket_call(GEMDOS_OP_FSENDMSG, 3, 1);
	m68k_write_memory_32(frame + 8, RIGHTS_FLAG | RESULT_FLAG);
	m68k_write_memory_32(control, 0xaabbccdd);
	memset((void *)(uintptr_t)address, 0, expected_capacity);
	socket_call(GEMDOS_OP_FRECVMSG, 3, 1);
	assert(m68k_read_memory_32(header + 4) == sizeof(guest_ipv6));
	assert(m68k_read_memory_32(header + 20) == 0 && m68k_read_memory_32(header + 24) == 0x10);
	assert(m68k_read_memory_32(control) == 0xaabbccdd);
	assert(!memcmp((void *)(uintptr_t)address, guest_ipv6, sizeof(guest_ipv6)));
	assert(!memcmp((void *)(uintptr_t)payload, "def", 3));
	m68k_write_memory_32(header + 8, PTOS_RAM_END - 8);
	socket_call(GEMDOS_OP_FRECVMSG, PTOS_EIMBA, 0);
	native_result = 0;
}

static void test_options(void)
{
	m68k_write_memory_32(frame + 4, 41);
	m68k_write_memory_32(frame + 8, 26);
	m68k_write_memory_32(frame + 12, address);
	m68k_write_memory_32(frame + 16, 4);
	m68k_write_memory_32(address, 0x01020304);
	socket_call(GEMDOS_OP_FSETSOCKOPT, 0, 1);
	m68k_write_memory_32(frame + 4, 0xffff);
	m68k_write_memory_32(frame + 8, 17);
	m68k_write_memory_32(frame + 16, length);
	m68k_write_memory_32(length, 64);
	m68k_write_memory_32(address + 12, 0xaabbccdd);
	socket_call(GEMDOS_OP_FGETSOCKOPT, 0, 1);
	assert(m68k_read_memory_32(length) == 12 && m68k_read_memory_32(address) == 0x01020304);
	assert(m68k_read_memory_32(address + 4) == 0x11223344 && m68k_read_memory_32(address + 8) == 0x55667788);
	assert(m68k_read_memory_32(address + 12) == 0xaabbccdd);
}

static void check_stats_error(uint16_t command, size_t size, int32_t error)
{
	uint8_t original[36];
	const void *guest = (void *)(uintptr_t)address;
	unsigned before = native_calls;

	assert(size <= sizeof(original));
	memcpy(original, guest, size);
	native_result = error;
	assert(ptos_file_control(GUEST_FD, address, command) == error);
	assert(native_calls == before + 1);
	assert(!memcmp(original, guest, size));
	native_result = 0;
}

static void test_controls(void)
{
	uint8_t *config = (void *)(uintptr_t)address;
	memset(config, 0, 76);
	m68k_write_memory_16(address, 1);
	m68k_write_memory_16(address + 2, 76);
	m68k_write_memory_32(address + 4, 0x12345678);
	memcpy(config + 32, guest_ipv4 + 4, 4);
	memcpy(config + 44, guest_ipv6 + 8, 16);
	expected_op = GEMDOS_OP_FCNTL;
	assert(ptos_file_control(GUEST_FD, address, 0x4951) == 0);
	assert(m68k_read_memory_32(address + 4) == 0x12345678);
	assert(ptos_file_control(GUEST_FD, address, 0x4952) == 0);
	assert(m68k_read_memory_32(address + 4) == 0x12345679 && m68k_read_memory_32(address + 8) == 5);
	assert(m68k_read_memory_16(address + 12) == 1500 && m68k_read_memory_16(address + 14) == 3);
	assert(config[60] == 0xfe && config[61] == 0x80);
	assert(!memcmp(config + 32, guest_ipv4 + 4, 4) && !memcmp(config + 44, guest_ipv6 + 8, 16));
	m68k_write_memory_16(address + 2, 28);
	assert(ptos_file_control(GUEST_FD, address, 0x4953) == 0);
	for (unsigned i = 0; i < 5; i++)
		assert(m68k_read_memory_32(address + 8 + i * 4) == stats_counters[i]);
	memset(config + 8, 0xcc, sizeof(stats_counters));
	check_stats_error(0x4953, 28, PTOS_ENOSYS);
	memset(config, 0, 36);
	memcpy(config, "vnet0", 6);
	memcpy(config + 16, guest_ipv4, sizeof(guest_ipv4));
	assert(ptos_file_control(GUEST_FD, address, 0x5310) == 0);
	memset(config + 18, 0, 18);
	assert(ptos_file_control(GUEST_FD, address, 0x530f) == 0);
	assert(!memcmp(config + 16, guest_ipv4, sizeof(guest_ipv4)));
	assert(ptos_file_control(GUEST_FD, address, 0x531d) == 0);
	for (unsigned i = 0; i < 5; i++)
		assert(m68k_read_memory_32(address + 16 + i * 4) == stats_counters[i]);
	memset(config + 16, 0xcc, sizeof(stats_counters));
	check_stats_error(0x531d, 36, -307);
	unsigned before = native_calls;
	assert(ptos_file_control(GUEST_FD, PTOS_RAM_END - 75, 0x4952) == PTOS_EIMBA);
	assert(ptos_file_control(GUEST_FD, address, 0x5333) == PTOS_ENOSYS);
	assert(native_calls == before);
	expected_op = 0;
}

void test_socket_marshalling(void)
{
	test_names();
	test_datagrams();
	test_options();
	test_controls();
}
