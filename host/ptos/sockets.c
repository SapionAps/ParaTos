#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "m68k.h"
#include "guest.h"
#include "memory.h"
#include "tasks.h"
#include "native.h"
#include "../../tos_errors.h"

/* FreeMiNT's trap frame uses 16-bit families and descriptors and 32-bit
 * lengths and pointers. Ports, flow info, IP addresses and payload stay
 * in byte order as stored in guest memory. */
enum { UNIX_ADDR_BYTES = 130, SOCKET_MSG_BYTES = 24, GUEST_IOV_MAX = 1024, RIGHTS_MAX = 16 };
enum { INET6_FAMILY = 10, INET6_SCOPE_OFFSET = 24, INET6_ADDR_BYTES = 28 };
#define MSG_RIGHTS 0x10000000L
#define MSG_RESULT 0x20000000L

typedef struct {
	uint16_t family;
	uint8_t data[128];
} native_address;

typedef struct {
	void *base;
	int32_t length;
} native_iov;

typedef struct {
	native_address *name;
	int32_t namelen;
	native_iov *iov;
	int32_t iovlen;
	int16_t *rights;
	int32_t rightslen;
	int32_t flags;
} native_message;

/* The hosted contract uses host-sized pointers for its mock provider. */
_Static_assert(sizeof(void *) != 4 || offsetof(native_message, flags) == SOCKET_MSG_BYTES, "MiNT message layout");
_Static_assert(sizeof(void *) != 4 || sizeof(native_iov) == 8, "MiNT iovec layout");
_Static_assert(sizeof(native_address) == UNIX_ADDR_BYTES, "MiNT UNIX address layout");

static int32_t address_in(native_address *addr, uint32_t source, uint32_t length)
{
	if (length <= 2 || length > sizeof(*addr)) return PTOS_EINVAL;
	if (!ptos_guest_range(source, length)) return PTOS_EIMBA;
	memset(addr, 0, sizeof(*addr));
	addr->family = m68k_read_memory_16(source);
	memcpy(addr->data, ptos_guest_buffer(source + 2, length - 2), length - 2);
	if (addr->family == INET6_FAMILY && length >= INET6_ADDR_BYTES)
	{
		uint32_t scope = m68k_read_memory_32(source + INET6_SCOPE_OFFSET);
		memcpy(addr->data + INET6_SCOPE_OFFSET - 2, &scope, sizeof(scope));
	}
	return 0;
}

static int32_t address_check(uint32_t address, int32_t length)
{
	if (length < 0) return PTOS_EINVAL;
	if (length > UNIX_ADDR_BYTES) length = UNIX_ADDR_BYTES;
	return length && !ptos_guest_range(address, length) ? PTOS_EIMBA : 0;
}

static void address_out(uint32_t dest, int32_t capacity, const native_address *name, int32_t size)
{
	if (capacity > size) capacity = size;
	if (capacity > (int32_t)sizeof(*name)) capacity = sizeof(*name);
	if (capacity >= 2)
	{
		int32_t byte_count = capacity;
		if (name->family == INET6_FAMILY && size == INET6_ADDR_BYTES && byte_count > INET6_SCOPE_OFFSET)
			byte_count = INET6_SCOPE_OFFSET;
		m68k_write_memory_16(dest, name->family);
		if (byte_count > 2)
			memcpy(ptos_guest_buffer(dest + 2, byte_count - 2), name->data, byte_count - 2);
		if (byte_count < capacity)
		{
			uint32_t scope;
			memcpy(&scope, name->data + INET6_SCOPE_OFFSET - 2, sizeof(scope));
			for (int32_t i = byte_count; i < capacity; i++)
				m68k_write_memory_8(dest + i, scope >> (8 * (INET6_ADDR_BYTES - i - 1)));
		}
	}
	else if (capacity == 1)
		m68k_write_memory_8(dest, name->family >> 8);
}

static int32_t guest_names(uint16_t fn, int32_t fd, uint32_t ptr, uint32_t lenptr)
{
	native_address name = {0};
	int32_t len = 0, capacity = 0, result;

	if (ptr)
	{
		if (!ptos_guest_range(lenptr, 4)) return PTOS_EIMBA;
		capacity = m68k_read_memory_32(lenptr);
		result = address_check(ptr, capacity);
		if (result < 0) return result;
		/* Stage the complete native address before truncating guest bytes.
		 * A short native copy can lose the high bytes of the IPv6 scope. */
		len = sizeof(name);
	}
	if (fn == GEMDOS_OP_FACCEPT)
		result = ptos_task_socket_io(fn, fd, ptr ? (intptr_t)&name : 0,
			ptr ? (intptr_t)&len : 0, 0, 0, 0, NULL);
	else
		result = ptos_call(fn, fd, ptr ? (intptr_t)&name : 0, ptr ? (intptr_t)&len : 0, 0);
	if (result < 0) return result;
	if (fn == GEMDOS_OP_FACCEPT)
	{
		int16_t accepted = result;
		int32_t status = ptos_file_adopt_handles(&accepted, 1);
		if (status < 0) return status;
	}
	if (ptr)
	{
		address_out(ptr, capacity, &name, len);
		m68k_write_memory_32(lenptr, len);
	}
	return result;
}

static int32_t guest_datagram(uint16_t fn, int32_t fd, uint32_t sp)
{
	uint32_t address = m68k_read_memory_32(sp + 4);
	int32_t length = m68k_read_memory_32(sp + 8);
	uint32_t flags = m68k_read_memory_32(sp + 12);
	uint32_t name_ptr = m68k_read_memory_32(sp + 16);
	uint32_t name_len = m68k_read_memory_32(sp + 20);
	int32_t capacity = 0, length_out = 0, result;
	native_address name = {0};
	const bool receive = fn == GEMDOS_OP_FRECVFROM;

	if (name_ptr)
	{
		if (receive)
		{
			if (!ptos_guest_range(name_len, 4)) return PTOS_EIMBA;
			capacity = m68k_read_memory_32(name_len);
			result = address_check(name_ptr, capacity);
			length_out = sizeof(name);
		}
		else
			result = address_in(&name, name_ptr, name_len);
		if (result < 0) return result;
	}
	/* GEMDOS consumes the payload directly in this process's address space. */
	result = ptos_task_socket_io(fn, fd, address, length, flags,
		name_ptr ? (intptr_t)&name : 0, receive ? (name_ptr ? (intptr_t)&length_out : 0) : (intptr_t)name_len, NULL);
	if (result >= 0 && receive && name_ptr)
	{
		address_out(name_ptr, capacity, &name, length_out);
		m68k_write_memory_32(name_len, length_out);
	}
	return result;
}

static int32_t guest_message(int32_t fd, bool receive, uint32_t header, uint32_t flags)
{
	native_message msg = {0};
	native_address name = {0};
	int16_t rights[RIGHTS_MAX];
	int32_t result;
	uint32_t header_size = SOCKET_MSG_BYTES + (receive && (flags & MSG_RESULT) ? 4 : 0);
	if (!ptos_guest_range(header, header_size)) return PTOS_EIMBA;

	uint32_t name_ptr = m68k_read_memory_32(header);
	int32_t capacity = m68k_read_memory_32(header + 4);
	uint32_t vector = m68k_read_memory_32(header + 8);
	int32_t count = m68k_read_memory_32(header + 12);
	uint32_t control = m68k_read_memory_32(header + 16);
	int32_t control_len = flags & MSG_RIGHTS ? m68k_read_memory_32(header + 20) : 0;
	if (count < 0 || count > GUEST_IOV_MAX || capacity < 0 || control_len < 0 || control_len % 2)
		return PTOS_EINVAL;
	if (!receive && control_len > (int32_t)sizeof(rights)) return TOS_EMSGSIZE;
	if (control_len > (int32_t)sizeof(rights)) control_len = sizeof(rights);
	if ((count && !ptos_guest_range(vector, count * 8)) ||
		(control_len && !ptos_guest_range(control, control_len))) return PTOS_EIMBA;
	if (name_ptr)
	{
		result = receive ? address_check(name_ptr, capacity) : address_in(&name, name_ptr, capacity);
		if (result < 0) return result;
		msg.name = &name;
		msg.namelen = receive ? UNIX_ADDR_BYTES : capacity;
	}

	if (count)
	{
		msg.iov = malloc(count * sizeof(*msg.iov));
		if (!msg.iov) return PTOS_ENSMEM;
	}
	msg.iovlen = count;
	msg.rights = control_len ? rights : NULL;
	msg.rightslen = control_len;
	for (int32_t i = 0; i < count; i++)
	{
		uint32_t ptr = m68k_read_memory_32(vector + i * 8);
		int32_t len = m68k_read_memory_32(vector + i * 8 + 4);
		msg.iov[i] = (native_iov){ (void *)(uintptr_t)ptr, len };
	}
	if (!receive)
	{
		for (int32_t i = 0; i < control_len / 2; i++)
		{
			int32_t native = ptos_file_handle((int16_t)m68k_read_memory_16(control + i * 2));
			if (native == PTOS_EIHNDL) { result = native; goto done; }
			rights[i] = native;
		}
		result = ptos_task_socket_io(GEMDOS_OP_FSENDMSG, fd, (intptr_t)&msg, flags, 0, 0, 0, msg.iov);
	}
	else
	{
		result = ptos_task_socket_io(GEMDOS_OP_FRECVMSG, fd, (intptr_t)&msg, flags, 0, 0, 0, msg.iov);
		if (result < 0) goto done;
		int32_t status = ptos_file_adopt_handles(rights, msg.rightslen / 2);
		if (status < 0) { result = status; goto done; }
		for (int32_t i = 0; i < msg.rightslen / 2; i++)
			m68k_write_memory_16(control + i * 2, rights[i]);
		if (name_ptr) address_out(name_ptr, capacity, &name, msg.namelen);
		m68k_write_memory_32(header + 4, msg.namelen);
		m68k_write_memory_32(header + 20, msg.rightslen);
		if (flags & MSG_RESULT) m68k_write_memory_32(header + SOCKET_MSG_BYTES, msg.flags);
	}
done:
	free(msg.iov);
	return result;
}

static int32_t guest_options(uint16_t fn, int32_t fd, uint32_t sp)
{
	uint32_t level = m68k_read_memory_32(sp + 4), option = m68k_read_memory_32(sp + 8);
	uint32_t value = m68k_read_memory_32(sp + 12), len = m68k_read_memory_32(sp + 16);
	int32_t native[3] = {0}, size, result;

	if (fn == GEMDOS_OP_FSETSOCKOPT)
	{
		/* The implemented local setters take a single MiNT LONG. */
		if (len != 4) return PTOS_EINVAL;
		if (!ptos_guest_range(value, 4)) return PTOS_EIMBA;
		native[0] = m68k_read_memory_32(value);
		return ptos_native_call6(fn, fd, level, option, (intptr_t)native, len, 0);
	}
	if (!ptos_guest_range(len, 4)) return PTOS_EIMBA;
	size = m68k_read_memory_32(len);
	if (size < 0) return PTOS_EINVAL;
	/* SO_PEERCRED contains three LONGs. Other supported options are scalar. */
	int32_t limit = level == 0xffff && option == 17 ? sizeof(native) : sizeof(native[0]);
	if (size > limit) size = limit;
	if (size && !ptos_guest_range(value, size)) return PTOS_EIMBA;
	result = ptos_native_call6(fn, fd, level, option, (intptr_t)native, (intptr_t)&size, 0);
	if (result >= 0)
	{
		for (int32_t i = 0; i < size / 4; i++) m68k_write_memory_32(value + i * 4, native[i]);
		m68k_write_memory_32(len, size);
	}
	return result;
}

/* The native and guest controls have the same offsets. Convert only the
 * scalar fields defined by each command, leaving address bytes untouched. */
enum {
	IP_IF_GET = 0x4950, IP_IF_SET = 0x4951, IP_IF_NEXT = 0x4952, IP_IF_STATS = 0x4953,
	MINT_SIOCGIFFLAGS = 0x530d, MINT_SIOCSIFFLAGS = 0x530e,
	MINT_SIOCGIFADDR = 0x530f, MINT_SIOCSIFADDR = 0x5310,
	MINT_SIOCGIFBRDADDR = 0x5313, MINT_SIOCGIFNETMASK = 0x5315,
	MINT_SIOCSIFNETMASK = 0x5316, MINT_SIOCGIFMTU = 0x531b,
	MINT_SIOCGIFSTATS = 0x531d, MINT_SIOCGIFHWADDR = 0x5332
};

typedef struct {
	uint16_t version, size;
	uint32_t id, flags;
	uint16_t mtu, unit;
	uint8_t data[60];
} native_if_config;

typedef struct {
	char name[16];
	union {
		uint32_t mtu;
		uint16_t flags;
		struct { uint16_t family; uint8_t data[14]; } ipv4;
		struct { uint16_t family, type, length; uint8_t address[8]; } link;
		uint32_t counters[5];
		uint8_t bytes[20];
	} value;
} native_if_request;

typedef struct {
	uint16_t version, size;
	uint32_t id, counters[5];
} native_if_stats;

_Static_assert(sizeof(native_if_config) == 76 && offsetof(native_if_config, data) == 16, "pTOS IP control layout");
_Static_assert(sizeof(native_if_request) == 36 && offsetof(native_if_request, value) == 16, "MiNT ifreq layout");
_Static_assert(sizeof(native_if_stats) == 28 && offsetof(native_if_stats, counters) == 8, "pTOS interface stats layout");

static void write_interface_counters(uint32_t address, const uint32_t counters[5])
{
	for (unsigned i = 0; i < 5; i++)
		m68k_write_memory_32(address + i * 4, counters[i]);
}

static int32_t native_interface_stats(int32_t fd, uint32_t address)
{
	native_if_stats stats = {0};
	if (!ptos_guest_range(address, sizeof(stats))) return PTOS_EIMBA;
	stats.version = m68k_read_memory_16(address);
	stats.size = m68k_read_memory_16(address + 2);
	stats.id = m68k_read_memory_32(address + 4);
	int32_t rc = ptos_call(GEMDOS_OP_FCNTL, fd, (intptr_t)&stats, IP_IF_STATS, 0);
	if (rc >= 0) write_interface_counters(address + 8, stats.counters);
	return rc;
}

static int32_t native_interface_config(int32_t fd, uint32_t address, uint16_t command)
{
	native_if_config config;
	if (!ptos_guest_range(address, sizeof(config))) return PTOS_EIMBA;
	config.version = m68k_read_memory_16(address);
	config.size = m68k_read_memory_16(address + 2);
	config.id = m68k_read_memory_32(address + 4);
	config.flags = m68k_read_memory_32(address + 8);
	config.mtu = m68k_read_memory_16(address + 12);
	config.unit = m68k_read_memory_16(address + 14);
	memcpy(config.data, ptos_guest_buffer(address + 16, sizeof(config.data)), sizeof(config.data));
	int32_t rc = ptos_call(GEMDOS_OP_FCNTL, fd, (intptr_t)&config, command, 0);
	if (rc >= 0 && command != IP_IF_SET)
	{
		m68k_write_memory_16(address, config.version);
		m68k_write_memory_16(address + 2, config.size);
		m68k_write_memory_32(address + 4, config.id);
		m68k_write_memory_32(address + 8, config.flags);
		m68k_write_memory_16(address + 12, config.mtu);
		m68k_write_memory_16(address + 14, config.unit);
		memcpy(ptos_guest_buffer(address + 16, sizeof(config.data)), config.data, sizeof(config.data));
	}
	return rc;
}

int32_t ptos_guest_interface_control(int32_t fd, uint32_t address, uint16_t command)
{
	native_if_request request = {0};
	bool set = false;
	switch (command)
	{
	case IP_IF_GET: case IP_IF_SET: case IP_IF_NEXT:
		return native_interface_config(fd, address, command);
	case IP_IF_STATS:
		return native_interface_stats(fd, address);
	case MINT_SIOCSIFFLAGS: case MINT_SIOCSIFADDR: case MINT_SIOCSIFNETMASK:
		set = true;
		break;
	case MINT_SIOCGIFFLAGS: case MINT_SIOCGIFADDR: case MINT_SIOCGIFBRDADDR: case MINT_SIOCGIFNETMASK:
	case MINT_SIOCGIFMTU: case MINT_SIOCGIFSTATS: case MINT_SIOCGIFHWADDR:
		break;
	default:
		return PTOS_ENOSYS;
	}
	if (!ptos_guest_range(address, sizeof(request))) return PTOS_EIMBA;
	memcpy(request.name, ptos_guest_buffer(address, sizeof(request.name)), sizeof(request.name));
	uint32_t value = address + sizeof(request.name);
	request.value.ipv4.family = m68k_read_memory_16(value);
	if (command == MINT_SIOCSIFADDR || command == MINT_SIOCSIFNETMASK)
		memcpy(request.value.ipv4.data, ptos_guest_buffer(value + 2, sizeof(request.value.ipv4.data)),
			sizeof(request.value.ipv4.data));
	int32_t rc = ptos_call(GEMDOS_OP_FCNTL, fd, (intptr_t)&request, command, 0);
	if (rc < 0 || set) return rc;

	memcpy(ptos_guest_buffer(value, sizeof(request.value.bytes)), request.value.bytes, sizeof(request.value.bytes));
	switch (command)
	{
	case MINT_SIOCGIFMTU:
		m68k_write_memory_32(value, request.value.mtu);
		break;
	case MINT_SIOCGIFSTATS:
		write_interface_counters(value, request.value.counters);
		break;
	case MINT_SIOCGIFHWADDR:
		m68k_write_memory_16(value + 2, request.value.link.type);
		m68k_write_memory_16(value + 4, request.value.link.length);
		/* The link family uses the same offset as IPv4 and flags. */
		/* fall through */
	default:
		m68k_write_memory_16(value, request.value.ipv4.family);
		break;
	}
	return rc;
}

int32_t ptos_guest_socket_call(uint16_t fn, uint32_t sp)
{
	if (fn == GEMDOS_OP_FSOCKET || fn == GEMDOS_OP_FSOCKETPAIR)
	{
		int32_t family = m68k_read_memory_32(sp + 2), type = m68k_read_memory_32(sp + 6);
		int32_t protocol = m68k_read_memory_32(sp + 10);
		if (fn == GEMDOS_OP_FSOCKET)
		{
			int32_t rc = ptos_call(fn, family, type, protocol, 0);
			if (rc < 0) return rc;
			int16_t fd = rc;
			rc = ptos_file_adopt_handles(&fd, 1);
			return rc < 0 ? rc : fd;
		}
		uint32_t output = m68k_read_memory_32(sp + 14);
		if (!ptos_guest_range(output, 4)) return PTOS_EIMBA;
		int16_t pair[2];
		int32_t rc = ptos_call(fn, family, type, protocol, (intptr_t)pair);
		if (rc < 0) return rc;
		rc = ptos_file_adopt_handles(pair, 2);
		if (rc < 0) return rc;
		m68k_write_memory_16(output, pair[0]);
		m68k_write_memory_16(output + 2, pair[1]);
		return 0;
	}
	int32_t fd = ptos_file_handle((int16_t)m68k_read_memory_16(sp + 2));
	if (fd == PTOS_EIHNDL) return fd;
	uint32_t first = m68k_read_memory_32(sp + 4);
	switch (fn)
	{
	case GEMDOS_OP_FACCEPT: case GEMDOS_OP_FGETPEERNAME: case GEMDOS_OP_FGETSOCKNAME:
		return guest_names(fn, fd, first, m68k_read_memory_32(sp + 8));
	case GEMDOS_OP_FCONNECT: case GEMDOS_OP_FBIND:
	{
		uint32_t len = m68k_read_memory_32(sp + 8);
		native_address address;
		int32_t rc = address_in(&address, first, len);
		if (rc < 0) return rc;
		if (fn == GEMDOS_OP_FCONNECT)
			return ptos_task_socket_io(fn, fd, (intptr_t)&address, len, 0, 0, 0, NULL);
		return ptos_call(fn, fd, (intptr_t)&address, len, 0);
	}
	case GEMDOS_OP_FLISTEN: return ptos_call(fn, fd, first, 0, 0);
	case GEMDOS_OP_FRECVMSG: case GEMDOS_OP_FSENDMSG:
		return guest_message(fd, fn == GEMDOS_OP_FRECVMSG, first, m68k_read_memory_32(sp + 8));
	case GEMDOS_OP_FRECVFROM: case GEMDOS_OP_FSENDTO:
		return guest_datagram(fn, fd, sp);
	case GEMDOS_OP_FSETSOCKOPT: case GEMDOS_OP_FGETSOCKOPT:
		return guest_options(fn, fd, sp);
	case GEMDOS_OP_FSHUTDOWN: return ptos_call(fn, fd, first, 0, 0);
	default: return PTOS_ENOSYS;
	}
}
