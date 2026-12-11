#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "aes_image.h"
#include "memory.h"
#include "guest.h"
#include "tasks.h"
#include "vdi.h"
#include "../../prg_image.h"

typedef struct block {
	struct block *next;
	uint32_t start, size, owner, prefix;
	int image;
#ifdef PARATOS_NATIVE_AES
	uint64_t allocation_id;
#endif
#if defined(PARATOS_GUEST_AES) || defined(PARATOS_NATIVE_AES)
	char *command;
	uint32_t environment_bytes, accessory;
#endif
} block;

static block *blocks;
uint32_t ptos_process;

#ifdef PARATOS_NATIVE_AES
static uint64_t next_allocation;

uint64_t ptos_allocation_id(uint32_t address, uint32_t length)
{
	for (const block *b = blocks; b; b = b->next)
		if (b->owner == ptos_process && address >= b->start &&
		    address - b->start < b->size && length <= b->size - (address - b->start))
			return b->allocation_id;
	return 0;
}
#endif


static void release_block(block *b)
{
#if defined(PARATOS_GUEST_AES) || defined(PARATOS_NATIVE_AES)
	free(b->command);
#endif
	free(b);
}

#ifdef PARATOS_GUEST_AES
int ptos_stack_allocation_contains(uint32_t sp)
{
	/* A stack pointer can equal the top of its allocation. */
	for (const block *b = blocks; b; b = b->next)
		if ((b->owner == ptos_process || (b->image && b->start == ptos_process)) &&
			sp > b->start && sp <= b->start + b->size)
			return 1;
	return 0;
}

#endif

#if defined(PARATOS_GUEST_AES) || defined(PARATOS_NATIVE_AES)
const char *ptos_aes_launch_command(uint32_t image, uint32_t *environment_bytes, uint32_t *accessory)
{
	for (const block *b = blocks; b; b = b->next) {
		if (b->start != image || !b->image) continue;
		*environment_bytes = b->environment_bytes;
		*accessory = b->accessory;
		return b->command ? b->command : "GUEST.PRG";
	}
	return NULL;
}

void ptos_aes_set_launch_role(uint32_t image, uint32_t accessory)
{
	for (block *b = blocks; b; b = b->next)
		if (b->start == image && b->image) {
			b->accessory = accessory;
			return;
		}
}
#endif

void ptos_allocator_destroy(void)
{
	while (blocks)
	{
		block *next = blocks->next;
		ptos_drop_process(blocks->start);
		release_block(blocks);
		blocks = next;
	}
}

void ptos_allocator_init(void)
{
	ptos_allocator_destroy();
	ptos_process = 0;
}

static uint32_t gap(uint32_t start, uint32_t end, uint32_t need, uint32_t *largest)
{
	if (end - start > *largest) *largest = end - start;
	return need && end - start >= need ? start : 0;
}

int32_t ptos_alloc(int32_t size)
{
	if (size != -1 && (size <= 0 || (uint32_t)size > PTOS_GUEST_HEAP_END - PTOS_ALLOC_START))
		return PTOS_ENSMEM;
	uint32_t need = size == -1 ? 0 : ((uint32_t)size + 3) & ~3u;
	uint32_t start = PTOS_ALLOC_START, largest = 0, found = 0;
	block **at = &blocks;
	while (*at)
	{
		if ((found = gap(start, (*at)->start - (*at)->prefix, need, &largest))) break;
		start = (*at)->start + (*at)->size;
		at = &(*at)->next;
	}
	if (!found) found = gap(start, PTOS_GUEST_HEAP_END, need, &largest);
	if (size == -1) return largest;
	if (!found) return PTOS_ENSMEM;
	block *b = calloc(1,sizeof(*b));
	if (!b) return PTOS_ENSMEM;
	b->start = found; b->size = need; b->owner = ptos_process;
	b->image = 0;
#ifdef PARATOS_NATIVE_AES
	b->allocation_id = ++next_allocation;
#endif
	b->next = *at; *at = b;
	memset(ptos_guest_buffer(found, need), 0, need);
	return found;
}

int32_t ptos_free(uint32_t address)
{
	if (ptos_task_active_image(address) || ptos_task_active_environment(address)) return PTOS_EIMBA;
	for (block **at = &blocks; *at; at = &(*at)->next)
	{
		if ((*at)->start != address) continue;
		block *old = *at;
		*at = old->next;
		ptos_drop_process(old->start);
		release_block(old);
		return 0;
	}
	return PTOS_EIMBA;
}

void ptos_free_owned(uint32_t owner)
{
	for (block **at = &blocks; *at; )
	{
		if ((*at)->owner != owner) { at = &(*at)->next; continue; }
		block *old = *at;
		*at = old->next;
		ptos_drop_process(old->start);
		release_block(old);
	}
}

int32_t ptos_shrink(uint32_t address, int32_t size)
{
	if (size == 0) return ptos_free(address);
	if (ptos_task_active_environment(address)) return PTOS_EIMBA;
	if (size < 0 || (uint32_t)size > PTOS_GUEST_HEAP_END) return PTOS_EINVAL;
	uint32_t need = ((uint32_t)size + 3) & ~3u;
	for (block *b = blocks; b; b = b->next)
	{
		if (b->start != address) continue;
		if (ptos_task_active_image(address) &&
			(address != ptos_process || need < BP_SIZE + 8)) return PTOS_EIMBA;
		if (need > b->size) return -67; /* EGSBF */
		b->size = need;
		if (b->image) m68k_write_memory_32(address + BP_HIGH, address + need);
		return 0;
	}
	return PTOS_EIMBA;
}

void ptos_take_image(uint32_t bp)
{
	uint32_t env = m68k_read_memory_32(bp + BP_ENV);
	for (block *b = blocks; b; b = b->next)
		if (b->start == bp || b->start == env) b->owner = bp;
}

int ptos_image_valid(uint32_t bp)
{
	for (block *b = blocks; b; b = b->next)
		if (b->start == bp && b->size >= BP_SIZE &&
			m68k_read_memory_32(bp + BP_LOW) == bp &&
			m68k_read_memory_32(bp + BP_HIGH) <= bp + b->size)
			return 1;
	return 0;
}

int ptos_image_startable(uint32_t bp, int take_ownership)
{
	if (!ptos_image_valid(bp)) return 0;
	uint32_t high = m68k_read_memory_32(bp + BP_HIGH);
	uint32_t entry = m68k_read_memory_32(bp + BP_TEXT);
	if (high < bp + BP_SIZE + 8 || entry < PTOS_RAM_START ||
		entry > PTOS_GUEST_HEAP_END - 2 || (entry & 1)) return 0;
	uint32_t env = m68k_read_memory_32(bp + BP_ENV);
	int owned = 0, owns_env = !take_ownership;
	for (block *b = blocks; b; b = b->next)
	{
		if (b->start == bp) owned = b->image && b->owner == ptos_process;
		else if (b->start == env && b->owner == ptos_process && !b->image) owns_env = 1;
	}
	return owned && owns_env;
}

#ifdef PARATOS_PTOS_VDI
uint32_t ptos_linea_storage(uint32_t image)
{
	for (const block *b = blocks; b; b = b->next)
		if (b->start == image && b->image && b->prefix)
			return image - b->prefix;
	return 0;
}
#endif

int32_t ptos_basepage(const char *tail, const char *environment)
{
	uint32_t env_size = 0;
	while (env_size + 1 < PTOS_GUEST_ENV_MAX &&
		(environment[env_size] || environment[env_size + 1])) env_size++;
	if (env_size + 1 == PTOS_GUEST_ENV_MAX) return PTOS_ERANGE;
	env_size += 2;
	int32_t env = ptos_alloc(env_size);
	if (env < 0) return env;
	memcpy(ptos_guest_buffer(env, env_size), environment, env_size);
	uint32_t prefix = 0;
#ifdef PARATOS_PTOS_VDI
	/* Reserve the Line-A table below p_lowtpa. It lives with the image
	 * and stays in place if the program shrinks or is started again. */
	prefix = PTOS_LINEA_BYTES;
#endif
	int32_t size = ptos_alloc(-1);
	int32_t allocation = size >= BP_SIZE + 16 + (int32_t)prefix
		? ptos_alloc(size) : PTOS_ENSMEM;
	if (allocation < 0) { ptos_free(env); return allocation; }
	int32_t bp = allocation + prefix;
	size -= prefix;
	m68k_write_memory_32(bp + BP_LOW, bp);
	m68k_write_memory_32(bp + BP_HIGH, bp + size);
	m68k_write_memory_32(bp + BP_DTA, bp + BP_TAIL);
	m68k_write_memory_32(bp + BP_ENV, env);
	m68k_write_memory_32(bp + BP_PARENT, ptos_process);
	for (block *b = blocks; b; b = b->next) {
		if (b->start != (uint32_t)allocation) continue;
		b->start = bp;
		b->size = size;
		b->prefix = prefix;
		b->image = 1;
#if defined(PARATOS_GUEST_AES) || defined(PARATOS_NATIVE_AES)
		b->environment_bytes = env_size;
#endif
		break;
	}
	if ((uint8_t)tail[0] > 127) { ptos_free(bp); ptos_free(env); return PTOS_EINVAL; }
	memcpy(ptos_guest_buffer(bp + BP_TAIL, 128), tail, 128);
	int32_t captured = ptos_capture_process(bp);
	if (captured < 0) { ptos_free(bp); ptos_free(env); return captured; }
	return bp;
}

static int32_t read_exact(int32_t handle, void *buffer, uint32_t count)
{
	unsigned char *out = buffer;
	while (count)
	{
		int32_t n = ptos_call(GEMDOS_OP_FREAD, handle, count, (intptr_t)out, 0);
		if (n < 0) return n;
		if (!n || (uint32_t)n > count) return PTOS_EPLFMT;
		out += n; count -= n;
	}
	return 0;
}

int32_t ptos_is_prg(const char *path)
{
	unsigned char magic[2];
	int32_t handle = ptos_call(GEMDOS_OP_FOPEN, (intptr_t)path, 0, 0, 0);
	if (handle < 0) return handle;
	int32_t status = read_exact(handle, magic, sizeof(magic));
	int32_t closed = ptos_call(GEMDOS_OP_FCLOSE, handle, 0, 0, 0);
	if (status < 0 && status != PTOS_EPLFMT) return status;
	if (closed < 0) return closed;
	return status == 0 && magic[0] == 0x60 && magic[1] == 0x1a;
}

int32_t ptos_load(const char *path, const char *tail, const char *environment)
{
	unsigned char hdr[PRG_HEADER_SIZE];
	struct prg_image image;
	int32_t result = PTOS_EPLFMT, bp = 0;
	int32_t handle = ptos_call(GEMDOS_OP_FOPEN, (intptr_t)path, 0, 0, 0);
	if (handle < 0) return handle;
	result = read_exact(handle, hdr, sizeof(hdr));
	if (result < 0) goto done;
	result = PTOS_EPLFMT;
	if (prg_decode(hdr, &image) < 0) goto done;
	uint32_t text = image.text, data = image.data, bss = image.bss;
	if (text + data + bss > PTOS_GUEST_HEAP_END) goto done;
	bp = ptos_basepage(tail, environment);
	if (bp < 0) { result = bp; bp = 0; goto done; }
	uint32_t base = bp + BP_SIZE, high = m68k_read_memory_32(bp + BP_HIGH);
	if (high - base < 4096 || text + data + bss > high - base - 4096) { result = PTOS_ENSMEM; goto done; }
	m68k_write_memory_32(bp + BP_TEXT, base); m68k_write_memory_32(bp + BP_TLEN, text);
	m68k_write_memory_32(bp + BP_DATA, base + text); m68k_write_memory_32(bp + BP_DLEN, data);
	m68k_write_memory_32(bp + BP_BSS, base + text + data); m68k_write_memory_32(bp + BP_BLEN, bss);
	result = read_exact(handle, ptos_guest_buffer(base, text + data), text + data);
	if (result < 0) goto done;
	result = PTOS_EPLFMT;
	if (!image.absolute)
	{
		result = ptos_call(GEMDOS_OP_FSEEK, image.symbols, handle, 1, 0);
		if (result < 0) goto done;
		result = prg_relocate(ptos_guest_buffer(base, text + data), text + data,
			base, handle, read_exact);
		if (result < 0) goto done;
	}
#if defined(PARATOS_GUEST_AES) || defined(PARATOS_NATIVE_AES)
	for (block *b = blocks; b; b = b->next) {
		if (b->start != (uint32_t)bp) continue;
		char absolute[PTOS_PATH_MAX];
		result = ptos_absolute_path(path, absolute, sizeof(absolute));
		if (result < 0) goto done;
		b->command = strdup(absolute);
		if (!b->command) { result = PTOS_ENSMEM; goto done; }
		break;
	}
#endif
	result = bp;
done:
	{
		int32_t closed = ptos_call(GEMDOS_OP_FCLOSE, handle, 0, 0, 0);
		if (result >= 0 && closed < 0) result = closed;
	}
	if (result < 0 && bp > 0) { ptos_free(m68k_read_memory_32(bp + BP_ENV)); ptos_free(bp); }
	return result;
}
