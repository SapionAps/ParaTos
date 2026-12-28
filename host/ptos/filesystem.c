#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "native.h"
#include "memory.h"
#include "guest.h"
#include "filesystem.h"

_Static_assert(offsetof(ptos_native_dta, size) == 28, "native DTA size offset");
_Static_assert(offsetof(ptos_native_dta, name) == 32, "native DTA name offset");
_Static_assert(sizeof(ptos_native_dta) == 48, "native DTA size");
_Static_assert(offsetof(ptos_native_xattr, size) == 20, "native XATTR size offset");
_Static_assert(offsetof(ptos_native_xattr, stamp) == 32, "native XATTR date offset");
_Static_assert(sizeof(ptos_native_xattr) == 56, "native XATTR size");
_Static_assert(sizeof(ptos_native_stat64) == 128, "native STAT size");
_Static_assert(offsetof(ptos_native_stat64, access) == 36, "native STAT timestamp offset");
_Static_assert(offsetof(ptos_native_stat64, size) == 72, "native STAT size offset");

/* Guest trap dispatch is serialized by the emulator CPU lock. */
static uint64_t last_search_cookie;
static ptos_search_state initial;
static ptos_search_state *current = &initial;

int32_t ptos_search(uint16_t function, const char *path, uint16_t attribute)
{
	uint32_t address = m68k_read_memory_32(ptos_process + BP_DTA);
	ptos_guest_buffer(address, 44);
	int first = function == GEMDOS_OP_FSFIRST;
	uint64_t cookie = first ? 0 : m68k_read_memory_64(address);
	if (first && last_search_cookie == UINT64_MAX) return PTOS_ENHNDL;
	ptos_search_record **link = &current->searches;
	while (*link) {
		if ((*link)->owner == ptos_process &&
		    (first ? (*link)->address == address : (*link)->cookie == cookie)) break;
		link = &(*link)->next;
	}
	ptos_search_record *record = *link;
	if (!record) {
		if (!first) return PTOS_ENMFIL;
		record = ptos_search_new();
		if (!record) return PTOS_ENSMEM;
		record->owner = ptos_process;
		record->address = address;
		*link = record;
	}
	ptos_native_dta dta = {0};
	int32_t result = ptos_search_read(record, &dta, path, attribute, first);
	if (!result && first) {
		cookie = record->active ? ++last_search_cookie : 0;
		record->cookie = cookie;
	}
	if (!record->active) {
		*link = record->next;
		free(record);
	}
	if (result < 0) return result;
	if (first) {
		m68k_write_memory_64(address, cookie);
		for (unsigned int i = sizeof(cookie); i < 21; i++) m68k_write_memory_8(address + i, 0);
	}
	m68k_write_memory_8(address + 21, dta.attribute);
	m68k_write_memory_16(address + 22, dta.time);
	m68k_write_memory_16(address + 24, dta.date);
	m68k_write_memory_32(address + 26, dta.size);
	for (unsigned int i = 0; i < sizeof(dta.name); i++)
		m68k_write_memory_8(address + 30 + i, (uint8_t)dta.name[i]);
	return result;
}

int32_t ptos_disk_free(uint32_t buffer, uint16_t drive)
{
	ptos_guest_buffer(buffer, 16);
	uint32_t values[4] = {0};
	int32_t result = ptos_call(GEMDOS_OP_DFREE, (intptr_t)values, drive, 0, 0);
	if (result >= 0)
		for (unsigned int i = 0; i < 4; i++) m68k_write_memory_32(buffer + i * 4, values[i]);
	return result;
}

static void write_xattr(uint32_t buffer, const ptos_native_xattr *value)
{
	m68k_write_memory_16(buffer, value->mode);
	m68k_write_memory_32(buffer + 2, value->index);
	const uint16_t short_fields[] = {value->dev, value->rdev, value->nlink, value->uid, value->gid};
	for (unsigned int i = 0; i < 5; i++) m68k_write_memory_16(buffer + 6 + i * 2, short_fields[i]);
	m68k_write_memory_32(buffer + 16, value->size);
	m68k_write_memory_32(buffer + 20, value->blksize);
	m68k_write_memory_32(buffer + 24, value->blocks);
	for (unsigned int i = 0; i < 3; i++)
	{
		m68k_write_memory_16(buffer + 28 + i * 4, value->stamp[i].time);
		m68k_write_memory_16(buffer + 30 + i * 4, value->stamp[i].date);
	}
	m68k_write_memory_16(buffer + 40, value->attribute);
	m68k_write_memory_16(buffer + 42, value->reserved1);
	m68k_write_memory_32(buffer + 44, value->reserved2[0]);
	m68k_write_memory_32(buffer + 48, value->reserved2[1]);
}

int32_t ptos_xattr(uint16_t flag, const char *path, uint32_t buffer)
{
	ptos_guest_buffer(buffer, 52);
	ptos_native_xattr value = {0};
	int32_t result = ptos_call(GEMDOS_OP_FXATTR, flag, (intptr_t)path, (intptr_t)&value, 0);
	if (result < 0) return result;
	write_xattr(buffer, &value);
	return result;
}

static void write_stat64(uint32_t buffer, const ptos_native_stat64 *value)
{
#define WRITE_STAT(bits, field) \
	m68k_write_memory_##bits(buffer + offsetof(ptos_native_stat64, field), value->field)
	WRITE_STAT(64, device);
	WRITE_STAT(32, inode);
	WRITE_STAT(32, mode);
	WRITE_STAT(32, links);
	WRITE_STAT(32, uid);
	WRITE_STAT(32, gid);
	WRITE_STAT(64, special_device);
	WRITE_STAT(64, access.seconds);
	WRITE_STAT(32, access.nanoseconds);
	WRITE_STAT(64, modification.seconds);
	WRITE_STAT(32, modification.nanoseconds);
	WRITE_STAT(64, change.seconds);
	WRITE_STAT(32, change.nanoseconds);
	WRITE_STAT(64, size);
	WRITE_STAT(64, blocks);
	WRITE_STAT(32, block_size);
	WRITE_STAT(32, flags);
	WRITE_STAT(32, generation);
	for (unsigned i = 0; i < sizeof(value->reserved) / sizeof(value->reserved[0]); i++)
		m68k_write_memory_32(buffer + offsetof(ptos_native_stat64, reserved) + i * 4, value->reserved[i]);
#undef WRITE_STAT
}

int32_t ptos_stat_path(uint16_t flag, const char *path, uint32_t buffer)
{
	ptos_native_stat64 value = {0};
	if (!ptos_guest_range(buffer, sizeof(value))) return PTOS_EIMBA;
	int32_t result = ptos_call(GEMDOS_OP_FSTAT64, (int16_t)flag, (intptr_t)path, (intptr_t)&value, 0);
	if (result >= 0) write_stat64(buffer, &value);
	return result;
}

int32_t ptos_stat_fd(int16_t fd, uint32_t buffer)
{
	int32_t handle = ptos_file_handle(fd);
	if (handle == PTOS_EIHNDL) return handle;
	ptos_native_stat64 value = {0};
	if (!ptos_guest_range(buffer, sizeof(value))) return PTOS_EIMBA;
	int32_t result = ptos_call(GEMDOS_OP_FFSTAT64, handle, (intptr_t)&value, 0, 0);
	if (result >= 0) write_stat64(buffer, &value);
	return result;
}

/* A native directory handle is visible only to the basepage that opened it.
 * The native PROCESS reclaims all handles if the emulator itself exits. */
typedef struct directory_handle {
	struct directory_handle *next;
	uint32_t owner;
	int32_t handle;
	int16_t mode;
} directory_handle;

/* In-place overlays share their native descriptor table. Hide all cursors
 * in that table, including those owned by a different guest basepage. */
int ptos_filesystem_private_fd(int32_t fd)
{
	for (directory_handle *d = current->directories; d; d = d->next)
		if (d->handle == fd) return 1;
	for (ptos_search_record *s = current->searches; s; s = s->next)
		if (s->active && s->fd == fd) return 1;
	return 0;
}

static directory_handle **directory_slot(int32_t handle)
{
	directory_handle **p = &current->directories;
	while (*p && ((*p)->owner != ptos_process || (*p)->handle != handle))
		p = &(*p)->next;
	return p;
}

int32_t ptos_directory_open(const char *path, int16_t mode)
{
	directory_handle *entry = malloc(sizeof(*entry));
	if (!entry) return PTOS_ENSMEM;
	int32_t handle = ptos_native_dir_open(path, mode);
	if (handle < 0) {
		free(entry);
		return handle;
	}
	*entry = (directory_handle){current->directories, ptos_process, handle, mode};
	current->directories = entry;
	return handle;
}

int32_t ptos_directory_control(uint16_t fn, int32_t handle)
{
	directory_handle **slot = directory_slot(handle);
	directory_handle *entry = *slot;
	if (!entry) return PTOS_EIHNDL;
	if (fn == GEMDOS_OP_DREWINDDIR) return ptos_native_dir_rewind(handle);
	int32_t result = ptos_native_dir_close(handle);
	*slot = entry->next;
	free(entry);
	return result;
}

static int overlaps(uint32_t a, uint32_t asize, uint32_t b, uint32_t bsize)
{
	return a <= b ? b - a < asize : a - b < bsize;
}

int32_t ptos_directory_read(uint16_t fn, int16_t size, int32_t handle,
	uint32_t buffer, uint32_t attribute, uint32_t status)
{
	if (size <= 0) return PTOS_ERANGE;
	if (!ptos_guest_range(buffer, size)) return PTOS_EIMBA;
	int extended = fn == GEMDOS_OP_DXREADDIR;
	if (extended) {
		if (!ptos_guest_range(attribute, 52) || !ptos_guest_range(status, 4))
			return PTOS_EIMBA;
		if (overlaps(buffer, size, attribute, 52) || overlaps(buffer, size, status, 4) ||
			overlaps(attribute, 52, status, 4)) return PTOS_EINVAL;
	}
	directory_handle *entry = *directory_slot(handle);
	if (!entry) return PTOS_EIHNDL;
	void *record = ptos_guest_buffer(buffer, size);
	ptos_native_xattr metadata;
	int32_t xret = 0;
	int32_t result = ptos_native_dir_read(size, handle, record,
		extended ? &metadata : NULL, extended ? &xret : NULL);
	if (result < 0) return result;
	if (entry->mode == 0) {
		uint32_t index;
		memcpy(&index, record, sizeof(index));
		m68k_write_memory_32(buffer, index);
	}
	if (extended) {
		if (!xret) write_xattr(attribute, &metadata);
		m68k_write_memory_32(status, xret);
	}
	return result;
}

void ptos_filesystem_drop(uint32_t owner)
{
	directory_handle **dir = &current->directories;
	while (*dir) {
		directory_handle *entry = *dir;
		if (entry->owner != owner) { dir = &entry->next; continue; }
		ptos_native_dir_close(entry->handle);
		*dir = entry->next;
		free(entry);
	}
	ptos_search_record **link = &current->searches;
	while (*link) {
		ptos_search_record *p = *link;
		if (p->owner != owner) { link = &p->next; continue; }
		*link = p->next;
		ptos_search_close(p);
		free(p);
	}
}

void ptos_filesystem_cleanup(void)
{
	while (current->searches) ptos_filesystem_drop(current->searches->owner);
	while (current->directories) ptos_filesystem_drop(current->directories->owner);
}

void ptos_filesystem_select(ptos_search_state *state)
{
	current = state ? state : &initial;
}

/* A reaped native PROCESS has already discarded the corresponding cursors. */
void ptos_filesystem_retire(ptos_search_state *state)
{
	while (state->directories) {
		directory_handle *entry = state->directories;
		state->directories = entry->next;
		free(entry);
	}
	while (state->searches)
	{
		ptos_search_record *p = state->searches;
		state->searches = p->next;
		free(p);
	}
}

void ptos_filesystem_fork_child(void)
{
	/* The kernel omits these close-on-fork bindings from the child. Discard
	 * their copied metadata without closing descriptors in the child table. */
	ptos_filesystem_retire(current);
}
