#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "m68k.h"
#include "guest.h"
#include "memory.h"
#include "tasks.h"
#include "native.h"
#include "../../tos_errors.h"

/* FreeMiNT's trap frame uses 16-bit families and descriptors, 32-bit
 * lengths and addresses. Only payload bytes and pathname bytes are flat. */
enum { UNIX_ADDR_BYTES = 130, SOCKET_MSG_BYTES = 24, GUEST_IOV_MAX = 1024, RIGHTS_MAX = 16 };
#define MSG_RIGHTS 0x10000000L
#define MSG_RESULT 0x20000000L

typedef struct {
	uint16_t family;
	char path[128];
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

_Static_assert(offsetof(native_message, flags) == SOCKET_MSG_BYTES, "MiNT message layout");
_Static_assert(sizeof(native_iov) == 8, "MiNT iovec layout");
_Static_assert(sizeof(native_address) == UNIX_ADDR_BYTES, "MiNT UNIX address layout");

static int32_t address_in(native_address *addr, uint32_t source, uint32_t length)
{
	if (length <= 2 || length > sizeof(*addr)) return PTOS_EINVAL;
	if (!ptos_guest_range(source, length)) return PTOS_EIMBA;
	memset(addr, 0, sizeof(*addr));
	addr->family = m68k_read_memory_16(source);
	memcpy(addr->path, ptos_guest_buffer(source + 2, length - 2), length - 2);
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
		m68k_write_memory_16(dest, name->family);
		if (capacity > 2)
			memcpy(ptos_guest_buffer(dest + 2, capacity - 2), name->path, capacity - 2);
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
		len = capacity < UNIX_ADDR_BYTES ? capacity : UNIX_ADDR_BYTES;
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
			length_out = capacity < UNIX_ADDR_BYTES ? capacity : UNIX_ADDR_BYTES;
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
	if (count <= 0 || count > GUEST_IOV_MAX || capacity < 0 || control_len < 0 || control_len % 2)
		return PTOS_EINVAL;
	if (!receive && control_len > (int32_t)sizeof(rights)) return TOS_EMSGSIZE;
	if (control_len > (int32_t)sizeof(rights)) control_len = sizeof(rights);
	if (!ptos_guest_range(vector, count * 8) ||
		(control_len && !ptos_guest_range(control, control_len))) return PTOS_EIMBA;
	if (name_ptr)
	{
		result = receive ? address_check(name_ptr, capacity) : address_in(&name, name_ptr, capacity);
		if (result < 0) return result;
		msg.name = &name;
		msg.namelen = capacity < UNIX_ADDR_BYTES ? capacity : UNIX_ADDR_BYTES;
	}

	msg.iov = malloc(count * sizeof(*msg.iov));
	if (!msg.iov) return PTOS_ENSMEM;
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
	if (size > (int32_t)sizeof(native)) size = sizeof(native);
	if (size && !ptos_guest_range(value, size)) return PTOS_EIMBA;
	result = ptos_native_call6(fn, fd, level, option, (intptr_t)native, (intptr_t)&size, 0);
	if (result >= 0)
	{
		for (int32_t i = 0; i < size / 4; i++) m68k_write_memory_32(value + i * 4, native[i]);
		m68k_write_memory_32(len, size);
	}
	return result;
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
