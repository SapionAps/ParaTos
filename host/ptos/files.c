#include <stdlib.h>
#include "host.h"
#include "guest.h"
#include "memory.h"
#include "tasks.h"
#include "filesystem.h"
#include "aes_classic.h"

enum { FILE_LIMIT = 256, STANDARD_FILES = 6 };
enum { GUEST_POLLNVAL = 0x20 };
/* The in-place GO path is only used on legacy kernels. Its overlays share
 * one native PROCESS, so they need a local reference for each open file. */
typedef struct file_ref { unsigned int count; int owned; } file_ref;
typedef struct files {
	struct files *parent;
	file_ref *handles[FILE_LIMIT];
	int32_t saved[STANDARD_FILES];
} files;
static files root;
static files *current = &root;
static int legacy, legacy_auto;
typedef struct loaded_streams {
	struct loaded_streams *next;
	uint32_t bp, owner;
	int32_t handles[STANDARD_FILES];
} loaded_streams;
static loaded_streams *loaded;

struct ptos_clone_streams {
	size_t count;
	int restore;
	int32_t streams[STANDARD_FILES];
	int32_t inherited[];
};

static void close_streams(const int32_t handles[STANDARD_FILES])
{
	for (int i = 0; i < STANDARD_FILES; i++)
		if (handles[i] >= 0) ptos_call(GEMDOS_OP_FCLOSE, handles[i], 0, 0, 0);
}

static int32_t save_streams(int32_t handles[STANDARD_FILES])
{
	for (int i = 0; i < STANDARD_FILES; i++) handles[i] = PTOS_EIHNDL;
	for (int i = 0; i < STANDARD_FILES; i++)
	{
		int32_t r = ptos_call(GEMDOS_OP_FDUP, i, 0, 0, 0);
		if (r < 0 && r != PTOS_EIHNDL) { close_streams(handles); return r; }
		handles[i] = r;
	}
	return 0;
}

static int32_t restore_streams(const int32_t handles[STANDARD_FILES])
{
	int32_t result = 0;
	for (int i = 0; i < STANDARD_FILES; i++)
	{
		if (legacy || handles[i] < 0) ptos_call(GEMDOS_OP_FCLOSE, i, 0, 0, 0);
		if (handles[i] < 0) continue;
		int32_t r = ptos_call(GEMDOS_OP_FFORCE, i, handles[i], 0, 0);
		if (r < 0) result = r;
	}
	return result;
}

int32_t ptos_files_capture(uint32_t bp)
{
	loaded_streams *s = malloc(sizeof(*s));
	if (!s) return PTOS_ENSMEM;
	int32_t r = save_streams(s->handles);
	if (r < 0) { free(s); return r; }
	s->bp = bp; s->owner = ptos_process; s->next = loaded; loaded = s;
	return 0;
}

void ptos_files_drop(uint32_t bp)
{
	for (loaded_streams **at = &loaded; *at; at = &(*at)->next)
	{
		loaded_streams *s = *at;
		if (s->bp != bp) continue;
		*at = s->next;
		if (s->owner == ptos_process) close_streams(s->handles);
		free(s);
		return;
	}
}

static int private_handle(int32_t handle)
{
#ifdef PARATOS_NATIVE_AES
	if (handle >= 0 && ptos_aes_classic_next_fd(handle - 1) == handle) return 1;
#endif
	if (ptos_filesystem_private_fd(handle)) return 1;
	for (loaded_streams *s = loaded; s; s = s->next)
	{
		if (s->owner != ptos_process) continue;
		for (int i = 0; i < STANDARD_FILES; i++)
			if (s->handles[i] == handle) return 1;
	}
	return 0;
}

static int32_t remember(int32_t handle, int owned)
{
	if (handle < 0) return handle;
	if (handle < STANDARD_FILES || handle >= FILE_LIMIT) return PTOS_ENHNDL;
	file_ref *ref = malloc(sizeof(*ref));
	if (!ref) return PTOS_ENSMEM;
	ref->count = 1; ref->owned = owned;
	current->handles[handle] = ref;
	return handle;
}

static void release(files *f)
{
	for (int i = STANDARD_FILES; i < FILE_LIMIT; i++)
	{
		file_ref *ref = f->handles[i];
		if (!ref) continue;
		if (!--ref->count)
		{
			if (ref->owned) ptos_call(GEMDOS_OP_FCLOSE, i, 0, 0, 0);
			free(ref);
		}
		f->handles[i] = NULL;
	}
}

int32_t ptos_files_init(void)
{
	/* Borrow existing bindings for the in-place overlay. */
	char scratch;
	for (int i = STANDARD_FILES; i < FILE_LIMIT; i++)
	{
		if (private_handle(i)) continue;
		int32_t r = ptos_call(GEMDOS_OP_FREAD, i, 0, (intptr_t)&scratch, 0);
		if (r == PTOS_EIHNDL) continue;
		if (r < 0 && r != -36) { release(&root); return r; }
		r = remember(i, 0);
		if (r < 0) { release(&root); return r; }
	}
	legacy = 1;
	return 0;
}

int32_t ptos_file_handle(int32_t handle)
{
	if (handle >= -3 && handle < STANDARD_FILES) return handle;
	if (handle < STANDARD_FILES || handle > INT16_MAX || private_handle(handle)) return PTOS_EIHNDL;
	if (!legacy) return handle;
	if (handle >= FILE_LIMIT || !current->handles[handle]) return PTOS_EIHNDL;
	return handle;
}

int32_t ptos_file_control(int16_t handle, uint32_t arg, uint16_t command)
{
	int32_t fd = ptos_file_handle(handle);
	int32_t value, rc;

	if (fd == PTOS_EIHNDL) return fd;
	switch (command)
	{
	case 1: case 2: case 3: case 4: /* F_GETFD, F_SETFD, F_GETFL, F_SETFL */
		return ptos_call(GEMDOS_OP_FCNTL, fd, arg, command, 0);
	case 0x4601: case 0x4602: case 0x4605: /* FIONREAD, FIONWRITE, FIOEXCEPT */
		if (!ptos_guest_range(arg, 4)) return PTOS_EIMBA;
		rc = ptos_call(GEMDOS_OP_FCNTL, fd, (intptr_t)&value, command, 0);
		if (rc >= 0) m68k_write_memory_32(arg, value);
		return rc;
	default:
		return ptos_guest_interface_control(fd, arg, command);
	}
}

int32_t ptos_file_open(uint16_t fn, const char *path, uint16_t mode)
{
	int32_t handle = ptos_call(fn, (intptr_t)path, mode, 0, 0);
	if (handle < 0 || !legacy) return handle;
	int32_t r = remember(handle, 1);
	if (r < 0) ptos_call(GEMDOS_OP_FCLOSE, handle, 0, 0, 0);
	return r;
}

int32_t ptos_file_dup(int16_t handle)
{
	if (ptos_file_handle(handle) == PTOS_EIHNDL) return PTOS_EIHNDL;
	int32_t copy = ptos_call(GEMDOS_OP_FDUP, handle, 0, 0, 0);
	if (copy < 0 || !legacy) return copy;
	int32_t r = remember(copy, 1);
	if (r < 0) ptos_call(GEMDOS_OP_FCLOSE, copy, 0, 0, 0);
	return r;
}

int32_t ptos_file_close(int32_t handle)
{
	int32_t r = ptos_file_handle(handle);
	if (r == PTOS_EIHNDL) return r;
	if (!legacy || handle < STANDARD_FILES) return ptos_call(GEMDOS_OP_FCLOSE, handle, 0, 0, 0);
	file_ref *ref = current->handles[handle];
	current->handles[handle] = NULL;
	if (--ref->count) return 0;
	free(ref);
	return ptos_call(GEMDOS_OP_FCLOSE, handle, 0, 0, 0);
}

/* A native syscall has already installed these descriptors. Either register
 * every one in the legacy guest table or close the entire batch. */
int32_t ptos_file_adopt_handles(const int16_t *handles, unsigned count)
{
	if (!legacy) return 0;
	for (unsigned i = 0; i < count; i++)
	{
		int32_t result = remember(handles[i], 1);
		if (result < 0)
		{
			for (unsigned j = 0; j < i; j++) ptos_file_close(handles[j]);
			for (unsigned j = i; j < count; j++)
				ptos_call(GEMDOS_OP_FCLOSE, handles[j], 0, 0, 0);
			return result;
		}
	}
	return 0;
}

int32_t ptos_file_pipe(uint32_t output)
{
	int16_t handles[2];
	if (!ptos_guest_range(output, 4)) return PTOS_EIMBA;
	int32_t result = ptos_call(GEMDOS_OP_FPIPE, (intptr_t)handles, 0, 0, 0);
	if (result < 0) return result;
	result = ptos_file_adopt_handles(handles, 2);
	if (result < 0) return result;
	m68k_write_memory_16(output, handles[0]);
	m68k_write_memory_16(output + 2, handles[1]);
	return 0;
}

typedef struct guest_pollfd {
	int32_t fd;
	uint16_t events, revents;
} guest_pollfd;

typedef struct bound_pollfd {
	guest_pollfd poll;
	uint64_t binding;
} bound_pollfd;

static int32_t file_poll(uint16_t fn, uint32_t address, uint32_t count, uint32_t high, uint32_t low)
{
	const uint32_t bound_flag = UINT32_C(0x80000000);
	int bound = fn == GEMDOS_OP_FPOLL_TIME64 && (count & bound_flag) != 0;
	uint32_t length = bound ? count & ~bound_flag : count;
	uint32_t stride = bound ? sizeof(bound_pollfd) : sizeof(guest_pollfd);
	uint32_t concealed_count = 0;
	if (length > 1024 || (fn == GEMDOS_OP_FPOLL_TIME64 &&
		(int32_t)high < 0 && (high != UINT32_MAX || low != UINT32_MAX)))
		return PTOS_EINVAL;
	if (!length) return ptos_task_io4(fn, 0, count, high, low, NULL);
	if (!ptos_guest_range(address, length * stride)) return PTOS_EIMBA;
	uint8_t *entries = malloc(length * (stride + 1));
	if (!entries) return PTOS_ENSMEM;
	uint8_t *concealed = entries + length * stride;
	for (uint32_t i = 0; i < length; i++)
	{
		uint32_t at = address + i * stride;
		guest_pollfd *entry = (void *)(entries + i * stride);
		int32_t fd = m68k_read_memory_32(at);
		/* Hidden emulator descriptors must appear invalid to guest polling. */
		concealed[i] = fd >= 0 && ((fn == GEMDOS_OP_FPOLL && fd > INT16_MAX) || private_handle(fd) ||
			(legacy && (fd > INT16_MAX || ptos_file_handle(fd) == PTOS_EIHNDL)));
		if (concealed[i]) { fd = -1; concealed_count++; }
		*entry = (guest_pollfd){fd, m68k_read_memory_16(at + 4), 0};
		if (bound) ((bound_pollfd *)entry)->binding = (uint64_t)m68k_read_memory_32(at + 8) << 32 |
			m68k_read_memory_32(at + 12);
	}
	if (concealed_count) high = low = 0;
	int32_t result = ptos_task_io4(fn, (intptr_t)entries, count, high, low, entries);
	if (fn == GEMDOS_OP_FPOLL && result == PTOS_ENOSYS)
		result = ptos_task_io4(GEMDOS_OP_FPOLL_TIME64, (intptr_t)entries, count,
			high == UINT32_MAX ? UINT32_MAX : 0, high, entries);
	if (result >= 0)
		for (uint32_t i = 0; i < length; i++)
		{
			uint32_t at = address + i * stride;
			const guest_pollfd *entry = (const void *)(entries + i * stride);
			m68k_write_memory_16(at + 6, concealed[i] ? GUEST_POLLNVAL : entry->revents);
			if (bound)
			{
				uint64_t binding = ((const bound_pollfd *)entry)->binding;
				m68k_write_memory_32(at + 8, binding >> 32);
				m68k_write_memory_32(at + 12, binding);
			}
		}
	free(entries);
	return result < 0 ? result : result + (int32_t)concealed_count;
}

int32_t ptos_file_poll(uint32_t address, uint32_t count, uint32_t high, uint32_t low)
{
	return file_poll(GEMDOS_OP_FPOLL_TIME64, address, count, high, low);
}

int32_t ptos_file_poll_legacy(uint32_t address, uint32_t count, int32_t timeout)
{
	if (!count)
	{
		int32_t result = ptos_task_io4(GEMDOS_OP_FPOLL, 0, 0, timeout, 0, NULL);
		if (result != PTOS_ENOSYS) return result;
		return ptos_file_poll(0, 0, timeout < 0 ? UINT32_MAX : 0,
			timeout < 0 ? UINT32_MAX : (uint32_t)timeout);
	}
	return file_poll(GEMDOS_OP_FPOLL, address, count, timeout < 0 ? UINT32_MAX : (uint32_t)timeout, 0);
}

int32_t ptos_file_select(uint16_t timeout, uint32_t read, uint32_t write, uint32_t except)
{
	uint32_t addresses[3] = { read, write, except };
	uint32_t *values[3] = { NULL, NULL, NULL };
	uint32_t *masks = calloc(3, sizeof(*masks));
	uint32_t requested = 0;
	int32_t result = 0;
	if (!masks) return PTOS_ENSMEM;
	for (unsigned i = 0; i < 3; i++)
	{
		if (!addresses[i]) continue;
		if (!ptos_guest_range(addresses[i], 4)) { result = PTOS_EIMBA; goto done; }
		values[i] = &masks[i];
		for (unsigned j = 0; j < i; j++)
			if (addresses[i] == addresses[j]) { values[i] = values[j]; break; }
		*values[i] = m68k_read_memory_32(addresses[i]);
		requested |= *values[i];
	}
	for (unsigned i = 0; i < 32; i++)
		if ((requested & (UINT32_C(1) << i)) && ptos_file_handle(i) == PTOS_EIHNDL)
		{
			for (unsigned j = 0; j < 3; j++)
				if (values[j]) m68k_write_memory_32(addresses[j], 0);
			result = PTOS_EIHNDL;
			goto done;
		}
	result = ptos_task_io4(GEMDOS_OP_FSELECT, timeout, (intptr_t)values[0],
		(intptr_t)values[1], (intptr_t)values[2], masks);
	if (result >= 0 || result == PTOS_EIHNDL)
		for (unsigned i = 0; i < 3; i++)
			if (values[i]) m68k_write_memory_32(addresses[i], *values[i]);
done:
	free(masks);
	return result;
}

int32_t ptos_file_force(int16_t standard, int16_t handle)
{
	if (standard < 0 || standard >= STANDARD_FILES ||
		(handle >= 0 && handle < STANDARD_FILES) || ptos_file_handle(handle) == PTOS_EIHNDL)
		return PTOS_EIHNDL;
	/* In-place overlays also run on hosts with the original handle table. */
	if (legacy) ptos_call(GEMDOS_OP_FCLOSE, standard, 0, 0, 0);
	return ptos_call(GEMDOS_OP_FFORCE, standard, handle, 0, 0);
}

int32_t ptos_files_push(uint32_t bp)
{
	files *child = calloc(1, sizeof(*child));
	if (!child) return PTOS_ENSMEM;
	int32_t r;
	if (!legacy)
	{
		r = ptos_files_init();
		if (r < 0) { free(child); return r; }
		legacy_auto = 1;
	}
	r = save_streams(child->saved);
	if (r < 0) goto failed;
	for (loaded_streams *s = loaded; s; s = s->next)
	{
		if (s->bp != bp || s->owner != ptos_process) continue;
		r = restore_streams(s->handles);
		if (r < 0)
		{
			restore_streams(child->saved); close_streams(child->saved);
			goto failed;
		}
		ptos_files_drop(bp);
		break;
	}
	for (int i = STANDARD_FILES; i < FILE_LIMIT; i++)
		if ((child->handles[i] = current->handles[i])) child->handles[i]->count++;
	child->parent = current; current = child;
	return 0;
failed:
	free(child);
	if (legacy_auto && current == &root)
	{
		release(&root);
		legacy = legacy_auto = 0;
	}
	return r;
}

int32_t ptos_files_pop(void)
{
	files *child = current;
	if (!child->parent) return PTOS_EINVAL;
	int32_t result = restore_streams(child->saved);
	close_streams(child->saved);
	release(child);
	current = child->parent; free(child);
	if (legacy_auto && current == &root)
	{
		release(&root);
		legacy = legacy_auto = 0;
	}
	return result;
}

void ptos_files_cleanup(void)
{
	while (current != &root) ptos_files_pop();
	release(&root);
	legacy = legacy_auto = 0;
}

/* Native descriptor inheritance also copies the emulator's private staged
 * stream duplicates. Record their numbers at launch, install just the chosen
 * image's streams in the child and drop every inherited private duplicate. */
int32_t ptos_clone_streams_prepare(uint32_t bp, ptos_clone_streams **out)
{
	size_t count = 0;
#ifdef PARATOS_NATIVE_AES
	for (int32_t fd = ptos_aes_classic_next_fd(-1); fd >= 0; fd = ptos_aes_classic_next_fd(fd))
		count++;
#endif
	for (loaded_streams *s = loaded; s; s = s->next)
		if (s->owner == ptos_process) count += STANDARD_FILES;
	if (!count) return 0;
	ptos_clone_streams *clone = malloc(sizeof(*clone) + count * sizeof(*clone->inherited));
	if (!clone) return PTOS_ENSMEM;
	clone->count = 0;
	clone->restore = 0;
#ifdef PARATOS_NATIVE_AES
	for (int32_t fd = ptos_aes_classic_next_fd(-1); fd >= 0; fd = ptos_aes_classic_next_fd(fd))
		clone->inherited[clone->count++] = fd;
#endif
	for (loaded_streams *s = loaded; s; s = s->next)
	{
		if (s->owner != ptos_process) continue;
		for (int i = 0; i < STANDARD_FILES; i++)
		{
			if (s->bp == bp) clone->streams[i] = s->handles[i];
			if (s->handles[i] >= 0) clone->inherited[clone->count++] = s->handles[i];
		}
		if (s->bp == bp) clone->restore = 1;
	}
	*out = clone;
	return 0;
}

int32_t ptos_clone_streams_install(const ptos_clone_streams *streams)
{
	if (!streams) return 0;
	int32_t result = streams->restore ? restore_streams(streams->streams) : 0;
	for (size_t i = 0; i < streams->count; i++)
		ptos_call(GEMDOS_OP_FCLOSE, streams->inherited[i], 0, 0, 0);
	return result;
}
