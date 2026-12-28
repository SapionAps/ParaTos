#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "m68k.h"
#include "host.h"
#include "memory.h"
#include "guest.h"
#include "filesystem.h"
#include "filesystem_contract.h"

void dispatch_gemdos_trap(void);
static int32_t error;
/* Linker wrappers count search allocations only during the isolated stress
 * section, whose native-call backend and guest-memory helpers do not allocate. */
static int track_search_allocations;
static unsigned int live_search_allocations, peak_search_allocations;
void *__real_calloc(size_t count, size_t size);
void __real_free(void *pointer);

void *__wrap_calloc(size_t count, size_t size)
{
	void *pointer = __real_calloc(count, size);
	if (track_search_allocations && pointer)
	{
		live_search_allocations++;
		if (live_search_allocations > peak_search_allocations)
			peak_search_allocations = live_search_allocations;
	}
	return pointer;
}

void __wrap_free(void *pointer)
{
	if (track_search_allocations && pointer)
	{
		assert(live_search_allocations > 0);
		live_search_allocations--;
	}
	__real_free(pointer);
}
static uint16_t last_function;
static int capture_pseudo_handles;
static intptr_t arguments[4];
static char first_path[1024], second_path[1024];
static int32_t wide_search_fd;

typedef struct {
	ptos_search_record base;
	int returned_second;
} test_cursor;

static unsigned int open_cursors;

ptos_search_record *ptos_search_new(void)
{
	return calloc(1, sizeof(test_cursor));
}

void ptos_search_close(ptos_search_record *record)
{
	if (record->active) {
		assert(open_cursors > 0);
		open_cursors--;
		record->active = 0;
	}
}

int32_t ptos_search_read(ptos_search_record *record, ptos_native_dta *value,
	const char *path, uint16_t attr, int first)
{
	test_cursor *cursor = (test_cursor *)record;
	last_function = first ? GEMDOS_OP_FSFIRST : GEMDOS_OP_FSNEXT;
	(void)attr;
	if (first) {
		ptos_search_close(record);
		if (!strcmp(path, "?:\\")) return -46;
		assert(!strcmp(path, "C:\\SEARCH\\*.TXT"));
		cursor->returned_second = 0;
	} else {
		assert(record->active);
		if (cursor->returned_second) {
			ptos_search_close(record);
			return PTOS_ENMFIL;
		}
		cursor->returned_second = 1;
	}
	if (error) {
		ptos_search_close(record);
		return error;
	}
	if (first) {
		record->fd = wide_search_fd ? wide_search_fd : (int32_t)(80 + open_cursors);
		record->active = 1;
		open_cursors++;
	}
	value->attribute = 0x21; value->time = 0x1234; value->date = 0x5678;
	value->size = first ? 0x12345678 : 0x12345679;
	strcpy(value->name, first ? "ONE.TXT" : "TWO.TXT");
	return 0;
}

int filesystem_test_native(uint16_t fn, intptr_t a, intptr_t b, intptr_t c, intptr_t d, int32_t *result)
{
	assert(fn != GEMDOS_OP_FSFIRST && fn != GEMDOS_OP_FSNEXT);
	switch (fn)
	{
	case GEMDOS_OP_DFREE: {
		uint32_t *values = (uint32_t *)a;
		values[0] = 0x11223344; values[1] = 0x55667788;
		values[2] = 0x80000000; values[3] = 0xffffffff;
		break;
	}
	case GEMDOS_OP_FXATTR: {
		ptos_native_xattr *value = (ptos_native_xattr *)c;
		memset(value, 0, sizeof(*value));
		value->mode = 0x8123; value->index = 0x12345678;
		value->dev = 0x1122; value->rdev = 0x3344; value->nlink = 0x5566;
		value->uid = 0x7788; value->gid = 0x99aa;
		value->size = 0x10203040; value->blksize = 0x50607080; value->blocks = 0x11223344;
		for (unsigned int i = 0; i < 3; i++) {
			value->stamp[i].time = 0x1234 + i; value->stamp[i].date = 0x5678 + i;
		}
		value->attribute = 0xabcd; value->reserved1 = 0x1357;
		value->reserved2[0] = 0x2468ace0; value->reserved2[1] = 0x1122aabb;
		break;
	}
	case GEMDOS_OP_FSTAT64:
	case GEMDOS_OP_FFSTAT64: {
		ptos_native_stat64 *value = (ptos_native_stat64 *)(fn == GEMDOS_OP_FSTAT64 ? c : b);
		*value = (ptos_native_stat64){
			.device = 0x1122334455667788, .inode = 0x12345678, .mode = 0040755,
			.special_device = 0x1020304050607080,
			.access = {-2, 0x11223344}, .modification = {0x1122334455, 50},
			.change = {0x6677889900, 60}, .size = 0x1020304050607, .blocks = 0x1122334455,
			.block_size = 512, .flags = 0x80818283, .generation = 0x10203040,
			.reserved = {0x12345678},
		};
		break;
	}
	case GEMDOS_OP_PRUSAGE: {
		uint32_t *values = (uint32_t *)a;
		for (unsigned int i = 0; i < 8; i++) values[i] = 0x12345678 + i;
		break;
	}
	case GEMDOS_OP_PGETEUID:
	case GEMDOS_OP_PGETEGID:
	case GEMDOS_OP_PGETAUID:
	case GEMDOS_OP_PSETAUID:
	case GEMDOS_OP_PGETPRIORITY:
	case GEMDOS_OP_PSETPRIORITY:
	case GEMDOS_OP_PNICE:
	case GEMDOS_OP_PUMASK: break;
	case GEMDOS_OP_DGETCWD: if (c > 0) strcpy((char *)a, "NATIVE"); break;
	case GEMDOS_OP_DPATHCONF:
	case GEMDOS_OP_FCHMOD:
	case GEMDOS_OP_FCHOWN:
	case GEMDOS_OP_DLOCK:
	case GEMDOS_OP_DCHROOT:
	case GEMDOS_OP_FLINK:
	case GEMDOS_OP_FSYMLINK:
	case GEMDOS_OP_FREADLINK:
	case GEMDOS_OP_FSYNC:
	case GEMDOS_OP_SSYNC: break;
	case GEMDOS_OP_FCLOSE:
	case GEMDOS_OP_FREAD:
	case GEMDOS_OP_FWRITE:
	case GEMDOS_OP_FSEEK:
	case GEMDOS_OP_FDATIME:
		if (!capture_pseudo_handles) return 0;
		break;
	case GEMDOS_OP_FPOLL_TIME64: {
		struct { int32_t fd; uint16_t events, revents; } entries[2];
		if (!wide_search_fd) return 0;
		assert(a && b == 2 && !c && !d);
		memcpy(entries, (const void *)a, sizeof(entries));
		assert(entries[0].fd == 6 && entries[1].fd == -1);
		entries[0].revents = entries[0].events;
		memcpy((void *)a, entries, sizeof(entries));
		last_function = fn;
		*result = 1;
		return 1;
	}
	default: return 0;
	}
	last_function = fn;
	arguments[0] = a; arguments[1] = b; arguments[2] = c; arguments[3] = d;
	first_path[0] = second_path[0] = 0;
	switch (fn) {
	case GEMDOS_OP_FXATTR:
	case GEMDOS_OP_FSTAT64: strcpy(first_path, (const char *)b); break;
	case GEMDOS_OP_FREADLINK: strcpy(first_path, (const char *)c); break;
	case GEMDOS_OP_FLINK:
	case GEMDOS_OP_FSYMLINK: strcpy(second_path, (const char *)b); /* fall through */
	case GEMDOS_OP_DPATHCONF:
	case GEMDOS_OP_FCHMOD:
	case GEMDOS_OP_FCHOWN:
	case GEMDOS_OP_DCHROOT: strcpy(first_path, (const char *)a); break;
	default: break;
	}
	*result = error ? error : ((fn == GEMDOS_OP_DGETCWD && c <= 0) ||
		(fn == GEMDOS_OP_FREADLINK && a <= 0)) ? PTOS_ERANGE : 0;
	return 1;
}

int32_t ptos_native_dir_open(const char *path, int16_t mode)
{
	assert(!strcmp(path, "C:\\SEARCH") && mode == 0);
	return 91;
}

int32_t ptos_native_dir_close(int32_t handle)
{
	assert(handle == 91);
	return 0;
}

int32_t ptos_native_dir_rewind(int32_t handle)
{
	assert(handle == 91);
	return 0;
}

int32_t ptos_native_dir_read(int16_t size, int32_t handle, void *record,
	ptos_native_xattr *metadata, int32_t *status)
{
	assert(size == 32 && handle == 91);
	uint32_t ino = 0xfe1289ab;
	memcpy(record, &ino, 4);
	strcpy((char *)record + 4, "Long name.txt");
	*metadata = (ptos_native_xattr){.index = ino, .size = 19};
	*status = error;
	return 0;
}

static int32_t invoke(uint32_t sp, uint16_t function)
{
	m68k_set_reg(M68K_REG_SP, sp);
	m68k_write_memory_16(sp, function);
	last_function = 0;
	dispatch_gemdos_trap();
	assert(last_function == function || (function == GEMDOS_OP_FSNEXT && !last_function));
	return (int32_t)m68k_get_reg(NULL, M68K_REG_D0);
}

static void test_pseudo_handle_traps(uint32_t sp, uint32_t buffer)
{
	capture_pseudo_handles = 1;
	for (int16_t handle = -1; handle >= -3; handle--) {
		m68k_write_memory_16(sp + 2, (uint16_t)handle);
		m68k_write_memory_32(sp + 4, 0);
		m68k_write_memory_32(sp + 8, buffer);
		assert(invoke(sp, GEMDOS_OP_FREAD) == 0 && arguments[0] == handle);
		assert(invoke(sp, GEMDOS_OP_FWRITE) == 0 && arguments[0] == handle);
		assert(invoke(sp, GEMDOS_OP_FCLOSE) == 0 && arguments[0] == handle);

		m68k_write_memory_32(sp + 2, 0);
		m68k_write_memory_16(sp + 6, (uint16_t)handle);
		m68k_write_memory_16(sp + 8, 0);
		assert(invoke(sp, GEMDOS_OP_FSEEK) == 0 && arguments[1] == handle);

		m68k_write_memory_32(buffer, 0x12345678);
		m68k_write_memory_32(sp + 2, buffer);
		m68k_write_memory_16(sp + 8, 1);
		assert(invoke(sp, GEMDOS_OP_FDATIME) == 0 && arguments[1] == handle);
	}
	capture_pseudo_handles = 0;
}

static void test_path_stat64(uint32_t sp, uint32_t out, uint32_t name)
{
	memset(ptos_guest_buffer(out - 1, 130), 0xa7, 130);
	m68k_write_memory_16(sp + 2, 1);
	m68k_write_memory_32(sp + 4, name);
	m68k_write_memory_32(sp + 8, out);
	error = PTOS_ENOSYS;
	assert(invoke(sp, GEMDOS_OP_FSTAT64) == PTOS_ENOSYS);
	for (unsigned i = 0; i < 130; i++) assert(m68k_read_memory_8(out - 1 + i) == 0xa7);

	error = 0;
	assert(invoke(sp, GEMDOS_OP_FSTAT64) == 0);
	assert(arguments[0] == 1 && !strcmp(first_path, "C:\\SEARCH\\*.TXT"));
	assert(m68k_read_memory_64(out) == 0x1122334455667788);
	assert(m68k_read_memory_32(out + 8) == 0x12345678);
	assert(m68k_read_memory_32(out + 12) == 0040755);
	assert(m68k_read_memory_64(out + 28) == 0x1020304050607080);
	assert(m68k_read_memory_64(out + 36) == UINT64_MAX - 1);
	assert(m68k_read_memory_32(out + 44) == 0x11223344);
	assert(m68k_read_memory_64(out + 48) == 0x1122334455);
	assert(m68k_read_memory_64(out + 60) == 0x6677889900);
	assert(m68k_read_memory_64(out + 72) == 0x1020304050607);
	assert(m68k_read_memory_64(out + 80) == 0x1122334455);
	assert(m68k_read_memory_32(out + 88) == 512);
	assert(m68k_read_memory_32(out + 92) == 0x80818283);
	assert(m68k_read_memory_32(out + 96) == 0x10203040);
	assert(m68k_read_memory_32(out + 100) == 0x12345678);
	assert(m68k_read_memory_32(out + 124) == 0);
	assert(m68k_read_memory_8(out - 1) == 0xa7 && m68k_read_memory_8(out + 128) == 0xa7);

	last_function = 0;
	assert(ptos_stat_path(1, first_path, PTOS_RAM_END - 127) == PTOS_EIMBA && !last_function);
}

static void test_fd_stat64(uint32_t sp, uint32_t out)
{
	memset(ptos_guest_buffer(out - 1, 130), 0xa7, 130);
	m68k_write_memory_16(sp + 2, (uint16_t)-1);
	m68k_write_memory_32(sp + 4, out);

	error = PTOS_ENOSYS;
	assert(invoke(sp, GEMDOS_OP_FFSTAT64) == PTOS_ENOSYS);
	for (unsigned i = 0; i < 130; i++) assert(m68k_read_memory_8(out - 1 + i) == 0xa7);

	error = 0;
	assert(invoke(sp, GEMDOS_OP_FFSTAT64) == 0 && arguments[0] == -1);
	assert(m68k_read_memory_32(out + 12) == 0040755);
	assert(m68k_read_memory_64(out + 72) == 0x1020304050607);
	assert(m68k_read_memory_8(out - 1) == 0xa7 && m68k_read_memory_8(out + 128) == 0xa7);

	last_function = 0;
	assert(ptos_stat_fd(-1, PTOS_RAM_END - 127) == PTOS_EIMBA && !last_function);
}

void test_filesystem(void)
{
	uint32_t previous = ptos_process;
	uint32_t bp = PTOS_ALLOC_START + 0x400, other = bp + 256;
	uint32_t sp = bp + 1024, out = sp + 513, dta2 = out + 128;
	uint32_t name = dta2 + 128, link = name + 128;
	ptos_process = bp;
	strcpy(ptos_guest_buffer(name, 32), "C:/SEARCH/*.TXT");
	strcpy(ptos_guest_buffer(link, 32), "C:/TARGET");
	test_path_stat64(sp, out, name);
	test_fd_stat64(sp, out);
	test_pseudo_handle_traps(sp, out);
	m68k_write_memory_32(bp + BP_DTA, out);
	m68k_write_memory_32(other + BP_DTA, out); /* same address, different guest */
	const int32_t errors[] = {-36, PTOS_ENOSYS, -46};
	for (unsigned int i = 0; i < sizeof(errors) / sizeof(errors[0]); i++)
	{
		error = errors[i];
		memset(ptos_guest_buffer(out - 1, 66), 0xa7, 66);
		m68k_write_memory_32(sp + 2, out); m68k_write_memory_16(sp + 6, 3);
		assert(invoke(sp, GEMDOS_OP_DFREE) == error && arguments[1] == 3);
		for (unsigned int j = 0; j < 66; j++) assert(m68k_read_memory_8(out - 1 + j) == 0xa7);
		m68k_write_memory_32(sp + 2, out);
		assert(invoke(sp, GEMDOS_OP_PRUSAGE) == error);
		for (unsigned int j = 0; j < 66; j++) assert(m68k_read_memory_8(out - 1 + j) == 0xa7);
		m68k_write_memory_16(sp + 2, 1); m68k_write_memory_32(sp + 4, name);
		m68k_write_memory_32(sp + 8, out);
		assert(invoke(sp, GEMDOS_OP_FXATTR) == error);
		assert(!strcmp(first_path, "C:\\SEARCH\\*.TXT"));
		for (unsigned int j = 0; j < 66; j++) assert(m68k_read_memory_8(out - 1 + j) == 0xa7);
		m68k_write_memory_32(sp + 2, name); m68k_write_memory_16(sp + 6, 0);
		assert(invoke(sp, GEMDOS_OP_FSFIRST) == error);
		assert(invoke(sp, GEMDOS_OP_FSNEXT) == PTOS_ENMFIL);
		for (unsigned int j = 0; j < 66; j++) assert(m68k_read_memory_8(out - 1 + j) == 0xa7);
	}
	error = 0;
	m68k_write_memory_32(sp + 2, out); m68k_write_memory_16(sp + 6, 3);
	assert(invoke(sp, GEMDOS_OP_DFREE) == 0);
	assert(m68k_read_memory_32(out) == 0x11223344 && m68k_read_memory_32(out + 4) == 0x55667788);
	assert(m68k_read_memory_32(out + 8) == 0x80000000 && m68k_read_memory_32(out + 12) == 0xffffffff);
	m68k_write_memory_16(sp + 2, 0); m68k_write_memory_32(sp + 4, name); m68k_write_memory_32(sp + 8, out);
	assert(invoke(sp, GEMDOS_OP_FXATTR) == 0);
	assert(m68k_read_memory_16(out) == 0x8123 && m68k_read_memory_32(out + 2) == 0x12345678);
	assert(m68k_read_memory_16(out + 6) == 0x1122 && m68k_read_memory_16(out + 14) == 0x99aa);
	assert(m68k_read_memory_32(out + 16) == 0x10203040 && m68k_read_memory_32(out + 24) == 0x11223344);
	assert(m68k_read_memory_32(out + 28) == 0x12345678 && m68k_read_memory_32(out + 36) == 0x1236567a);
	assert(m68k_read_memory_16(out + 40) == 0xabcd && m68k_read_memory_16(out + 42) == 0x1357);
	assert(m68k_read_memory_32(out + 44) == 0x2468ace0 && m68k_read_memory_32(out + 48) == 0x1122aabb);
	assert(m68k_read_memory_8(out - 1) == 0xa7 && m68k_read_memory_8(out + 52) == 0xa7);
	m68k_write_memory_32(sp + 2, name); m68k_write_memory_16(sp + 6, 0);
	assert(invoke(sp, GEMDOS_OP_FSFIRST) == 0);
	assert(m68k_read_memory_32(out + 26) == 0x12345678 && !strcmp((char *)ptos_guest_buffer(out + 30, 14), "ONE.TXT"));
	assert(m68k_read_memory_32(out + 22) == 0x12345678);
	assert(m68k_read_memory_64(out) != 0);
	for (unsigned int j = 8; j < 21; j++) assert(m68k_read_memory_8(out + j) == 0);
	uint32_t copy = dta2 + 64;
	memcpy(ptos_guest_buffer(copy, 44), ptos_guest_buffer(out, 44), 44);
	m68k_write_memory_32(bp + BP_DTA, dta2);
	assert(invoke(sp, GEMDOS_OP_FSFIRST) == 0);
	m68k_write_memory_32(bp + BP_DTA, out);
	ptos_process = other;
	assert(invoke(sp, GEMDOS_OP_FSNEXT) == -49);
	assert(invoke(sp, GEMDOS_OP_FSFIRST) == 0);
	ptos_filesystem_drop(other);
	assert(open_cursors == 2 && ptos_file_handle(80) == PTOS_EIHNDL);
	ptos_process = bp;
	assert(invoke(sp, GEMDOS_OP_FSNEXT) == PTOS_ENMFIL); /* child's expired cookie */
	m68k_write_memory_32(bp + BP_DTA, copy);
	assert(invoke(sp, GEMDOS_OP_FSNEXT) == 0 && m68k_read_memory_32(copy + 26) == 0x12345679);
	memcpy(ptos_guest_buffer(out, 44), ptos_guest_buffer(copy, 44), 44);
	m68k_write_memory_32(bp + BP_DTA, out);
	assert(invoke(sp, GEMDOS_OP_FSNEXT) == -49);
	m68k_write_memory_32(bp + BP_DTA, dta2);
	assert(invoke(sp, GEMDOS_OP_FSNEXT) == 0); /* independent search cursor */
	ptos_filesystem_drop(bp);
	assert(open_cursors == 0);
	assert(invoke(sp, GEMDOS_OP_FSNEXT) == -49);
	/* The cursor and a regular guest descriptor have the same low WORD. */
	wide_search_fd = 65542;
	m68k_write_memory_32(sp + 2, name); m68k_write_memory_16(sp + 6, 0);
	assert(invoke(sp, GEMDOS_OP_FSFIRST) == 0);
	assert(ptos_filesystem_private_fd(wide_search_fd) && !ptos_filesystem_private_fd(6));
	uint32_t poll = sp + 64;
	m68k_write_memory_32(poll, 6); m68k_write_memory_16(poll + 4, 1);
	m68k_write_memory_32(poll + 8, wide_search_fd); m68k_write_memory_16(poll + 12, 1);
	m68k_write_memory_32(sp + 2, poll); m68k_write_memory_32(sp + 6, 2);
	m68k_write_memory_32(sp + 10, 0); m68k_write_memory_32(sp + 14, 0);
	assert(invoke(sp, GEMDOS_OP_FPOLL_TIME64) == 2);
	assert(m68k_read_memory_16(poll + 6) == 1 && m68k_read_memory_16(poll + 14) == 0x20);
	ptos_filesystem_drop(bp);
	assert(!ptos_filesystem_private_fd(wide_search_fd) && !open_cursors);
	wide_search_fd = 0;

	/* A guest-endian index and independently marshalled metadata. */
	int32_t dir = ptos_directory_open("C:\\SEARCH", 0);
	assert(dir == 91 && ptos_file_dup(91) == PTOS_EIHNDL && ptos_file_close(91) == PTOS_EIHNDL);
	uint32_t metadata = out + 64, status = out + 120;
	assert(ptos_directory_read(GEMDOS_OP_DXREADDIR, 32, dir, out, out, status) == PTOS_EINVAL);
	assert(!ptos_directory_read(GEMDOS_OP_DXREADDIR, 32, dir, out, metadata, status));
	assert(m68k_read_memory_32(out) == 0xfe1289ab && !strcmp(ptos_guest_buffer(out + 4, 14), "Long name.txt"));
	assert(m68k_read_memory_32(metadata + 2) == 0xfe1289ab && !m68k_read_memory_32(status));
	m68k_write_memory_32(metadata + 2, 123);
	error = -36;
	assert(!ptos_directory_read(GEMDOS_OP_DXREADDIR, 32, dir, out, metadata, status));
	assert(m68k_read_memory_32(metadata + 2) == 123 && (int32_t)m68k_read_memory_32(status) == -36);
	error = 0;
	ptos_process = other;
	assert(ptos_directory_control(GEMDOS_OP_DCLOSEDIR, dir) == PTOS_EIHNDL);
	assert(ptos_file_handle(91) == PTOS_EIHNDL);
	ptos_process = bp;
	assert(!ptos_directory_control(GEMDOS_OP_DCLOSEDIR, dir));
	assert(ptos_directory_control(GEMDOS_OP_DCLOSEDIR, dir) == PTOS_EIHNDL);
	error = PTOS_ENOSYS;
	const uint16_t path_calls[] = {GEMDOS_OP_DPATHCONF, GEMDOS_OP_FCHMOD, GEMDOS_OP_FCHOWN, GEMDOS_OP_DCHROOT};
	for (unsigned int i = 0; i < sizeof(path_calls) / sizeof(path_calls[0]); i++)
	{
		m68k_write_memory_32(sp + 2, name); m68k_write_memory_16(sp + 6, 0xffff);
		m68k_write_memory_16(sp + 8, 0xffff);
		assert(invoke(sp, path_calls[i]) == PTOS_ENOSYS);
		assert(!strcmp(first_path, "C:\\SEARCH\\*.TXT"));
		if (path_calls[i] == GEMDOS_OP_DPATHCONF || path_calls[i] == GEMDOS_OP_FCHOWN) assert(arguments[1] == -1);
		if (path_calls[i] == GEMDOS_OP_FCHOWN) assert(arguments[2] == -1);
	}
	const uint16_t link_calls[] = {GEMDOS_OP_FLINK, GEMDOS_OP_FSYMLINK};
	for (unsigned int i = 0; i < sizeof(link_calls) / sizeof(link_calls[0]); i++)
	{
		m68k_write_memory_32(sp + 2, name); m68k_write_memory_32(sp + 6, link);
		assert(invoke(sp, link_calls[i]) == PTOS_ENOSYS);
		assert(!strcmp(first_path, "C:\\SEARCH\\*.TXT") && !strcmp(second_path, "C:\\TARGET"));
	}
	m68k_write_memory_16(sp + 2, 64); m68k_write_memory_32(sp + 4, out); m68k_write_memory_32(sp + 8, name);
	assert(invoke(sp, GEMDOS_OP_FREADLINK) == PTOS_ENOSYS && arguments[0] == 64);
	assert(!strcmp(first_path, "C:\\SEARCH\\*.TXT"));
	m68k_write_memory_32(sp + 2, out); m68k_write_memory_16(sp + 6, 0); m68k_write_memory_16(sp + 8, 64);
	assert(invoke(sp, GEMDOS_OP_DGETCWD) == PTOS_ENOSYS && arguments[1] == 0 && arguments[2] == 64);
	m68k_write_memory_16(sp + 2, 1); m68k_write_memory_16(sp + 4, 2);
	assert(invoke(sp, GEMDOS_OP_DLOCK) == PTOS_ENOSYS && arguments[0] == 1 && arguments[1] == 2);
	assert(invoke(sp, GEMDOS_OP_SSYNC) == PTOS_ENOSYS);
	m68k_write_memory_16(sp + 2, (uint16_t)-4);
	error = -10; /* native write fault */
	assert(invoke(sp, GEMDOS_OP_FSYNC) == error && arguments[0] == -4);
	error = 0;
	assert(invoke(sp, GEMDOS_OP_FSYNC) == 0 && arguments[0] == -4);
	error = PTOS_ENOSYS;
	const uint16_t process_calls[] = {GEMDOS_OP_PGETEUID, GEMDOS_OP_PGETEGID,
		GEMDOS_OP_PGETAUID, GEMDOS_OP_PSETAUID, GEMDOS_OP_PGETPRIORITY,
		GEMDOS_OP_PSETPRIORITY, GEMDOS_OP_PNICE, GEMDOS_OP_PUMASK};
	m68k_write_memory_16(sp + 2, 0xffff);
	m68k_write_memory_16(sp + 4, 0xffff); m68k_write_memory_16(sp + 6, 0xffff);
	for (unsigned int i = 0; i < sizeof(process_calls) / sizeof(process_calls[0]); i++)
		assert(invoke(sp, process_calls[i]) == PTOS_ENOSYS);
	assert(arguments[0] == -1);
	error = 0;
	m68k_write_memory_32(sp + 2, out);
	assert(invoke(sp, GEMDOS_OP_PRUSAGE) == 0);
	for (unsigned int i = 0; i < 8; i++) assert(m68k_read_memory_32(out + i * 4) == 0x12345678 + i);
	/* Non-positive signed lengths must reach the kernel even when the
	 * supplied guest pointer is unusable; only a native scratch is passed. */
	const int16_t sizes[] = {0, -1, INT16_MIN};
	const int32_t size_errors[] = {0, PTOS_ENOSYS};
	for (unsigned int e = 0; e < 2; e++)
		for (unsigned int i = 0; i < 3; i++)
		{
			error = size_errors[e];
			memset(ptos_guest_buffer(out, 64), 0xa7, 64);
			m68k_write_memory_32(sp + 2, PTOS_NATIVE_BASE);
			m68k_write_memory_16(sp + 6, 0); m68k_write_memory_16(sp + 8, sizes[i]);
			int32_t expected = error ? error : PTOS_ERANGE;
			assert(invoke(sp, GEMDOS_OP_DGETCWD) == expected);
			assert(arguments[0] != PTOS_NATIVE_BASE && arguments[2] == sizes[i]);
			m68k_write_memory_16(sp + 2, sizes[i]); m68k_write_memory_32(sp + 4, PTOS_NATIVE_BASE);
			m68k_write_memory_32(sp + 8, name);
			assert(invoke(sp, GEMDOS_OP_FREADLINK) == expected);
			assert(arguments[0] == sizes[i] && arguments[1] != PTOS_NATIVE_BASE);
			for (unsigned int j = 0; j < 64; j++) assert(m68k_read_memory_8(out + j) == 0xa7);
		}
	error = 0;
	m68k_write_memory_32(bp + BP_DTA, out);
	m68k_write_memory_32(other + BP_DTA, dta2);
	m68k_write_memory_32(sp + 2, name); m68k_write_memory_16(sp + 6, 0);
	assert(invoke(sp, GEMDOS_OP_FSFIRST) == 0);
	/* Keep the parent cursor open while an overlay uses twelve DTAs. */
	uint32_t child_dtas = sp + 4096;
	ptos_process = other;
	for (unsigned int i = 0; i < 12; i++) {
		m68k_write_memory_32(other + BP_DTA, child_dtas + i * 64);
		assert(invoke(sp, GEMDOS_OP_FSFIRST) == 0);
	}
	assert(open_cursors == 13);
	for (unsigned int i = 0; i < 12; i++) {
		m68k_write_memory_32(other + BP_DTA, child_dtas + i * 64);
		assert(invoke(sp, GEMDOS_OP_FSNEXT) == 0);
	}
	assert(ptos_search(GEMDOS_OP_FSFIRST, "?:\\", 0) == -46);
	assert(open_cursors == 12);
	ptos_filesystem_drop(other);
	assert(open_cursors == 1);
	ptos_process = bp;
	assert(invoke(sp, GEMDOS_OP_FSNEXT) == 0);
	ptos_filesystem_cleanup();
	assert(open_cursors == 0);
	/* Completed/failed searches on distinct temporary DTAs must not retain
	 * allocations or turn list traversal into a history of all past searches. */
	track_search_allocations = 1;
	for (unsigned int i = 0; i < 256; i++)
	{
		m68k_write_memory_32(bp + BP_DTA, sp + 8192 + i * 64);
		error = PTOS_ENOSYS;
		assert(ptos_search(GEMDOS_OP_FSFIRST, "C:\\SEARCH\\*.TXT", 0) == error);
		assert(live_search_allocations == 0);
		error = 0;
		assert(ptos_search(GEMDOS_OP_FSFIRST, "C:\\SEARCH\\*.TXT", 0) == 0);
		assert(live_search_allocations == 1);
		assert(ptos_search(GEMDOS_OP_FSNEXT, NULL, 0) == 0);
		assert(ptos_search(GEMDOS_OP_FSNEXT, NULL, 0) == PTOS_ENMFIL);
		assert(live_search_allocations == 0);
	}
	assert(open_cursors == 0 && peak_search_allocations == 1);
	track_search_allocations = 0;
	m68k_write_memory_32(bp + BP_DTA, out);
	ptos_process = previous;
}

void test_filesystem_retained(uint32_t child)
{
	uint32_t parent = ptos_process;
	uint32_t sp = child + 1024, out = child + 512, name = child + 640;
	assert(ptos_go(child, 0) == 0);
	m68k_write_memory_32(child + BP_DTA, out);
	strcpy(ptos_guest_buffer(name, 32), "C:/SEARCH/*.TXT");
	m68k_write_memory_32(sp + 2, name); m68k_write_memory_16(sp + 6, 0);
	assert(invoke(sp, GEMDOS_OP_FSFIRST) == 0);
	ptos_terminate(23);
	assert(ptos_process == parent && ptos_image_valid(child));
	assert(open_cursors == 0);
	uint32_t saved_sp = m68k_get_reg(NULL, M68K_REG_SP);
	/* The retained basepage still exists. Its terminated guest must no
	 * longer have a search, before the caller frees that image. */
	ptos_process = child;
	assert(invoke(sp, GEMDOS_OP_FSNEXT) == -49);
	ptos_process = parent;
	m68k_set_reg(M68K_REG_SP, saved_sp);
}
