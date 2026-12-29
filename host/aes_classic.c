#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(PARATOS_TRACE_AES) && !defined(PARATOS_ORTHOTOS)
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>

static void trace_aes(const char *format, ...)
{
	char line[192];
	va_list args;
	va_start(args, format);
	int length = vsnprintf(line, sizeof(line) - 2, format, args);
	va_end(args);
	if (length < 0)
		return;
	if (length > (int)sizeof(line) - 3)
		length = sizeof(line) - 3;
	line[length++] = '\r';
	line[length++] = '\n';
	(void)write(-2, line, length); /* GEMDOS AUX: */
}
#define AES_TRACE(...) trace_aes(__VA_ARGS__)
#else
#define AES_TRACE(...) ((void)0)
#endif

#include "aesopcodes.h"
#include "../byteorder.h"
#include "libaes_classic.h"
#include "libvdi_display.h"
#include "libaes.h"
#include "sysconf.h"
#include "pexecve.h"
#ifdef PARATOS_ORTHOTOS
#include "orthotos/aes_native.h"
#else
#include "ptos/aes_classic.h"
#include "ptos/guest.h"
#include "ptos/host.h"
#include "ptos/memory.h"
#include "ptos/tasks.h"
#define AES(function) function
#define classic_new(bytes) calloc(1, bytes)
#define classic_delete(pointer) free(pointer)
#define classic_open(path) ptos_call(GEMDOS_OP_FOPEN, (intptr_t)(path), 0, 0, 0)
#define classic_seek(fd, offset, mode) ptos_call(GEMDOS_OP_FSEEK, offset, fd, mode, 0)
#define classic_read(fd, address, bytes) ptos_call(GEMDOS_OP_FREAD, fd, bytes, address, 0)
#define classic_close(fd) ptos_call(GEMDOS_OP_FCLOSE, fd, 0, 0, 0)
#define CLASSIC_RESOURCE_LIMIT (PTOS_RAM_END - PTOS_ALLOC_START)
#endif

/* Released SDKs before the native message ABI retain the classic signatures
 * under their original symbols. With the new SDK, bind the guest ABI
 * explicitly so a native signature change cannot affect trap #2. */
#if !defined(PARATOS_ORTHOTOS) && !defined(PTOS_AES_NATIVE_MESSAGES)
#define mt_appl_read_16 mt_appl_read
#define mt_appl_write_16 mt_appl_write
#define mt_evnt_mesag_16 mt_evnt_mesag
#define mt_evnt_multi_16 mt_evnt_multi
#endif

enum {
	AESPB_CONTROL = 0,
	AESPB_GLOBAL = 4,
	AESPB_INTIN = 8,
	AESPB_INTOUT = 12,
	AESPB_ADDRIN = 16,
	AESPB_ADDROUT = 20,
	AESPB_BYTES = 24,
	AESGLOBAL_BYTES = 30,
};

static libaes_classic_memory classic_memory(const void *owner)
{
#ifdef PARATOS_ORTHOTOS
	(void)owner;
	return (libaes_classic_memory){.ram = {{1, USER_VA_LIMIT}}};
#else
	libaes_classic_memory memory = {
		.ram = {{PTOS_ALLOC_START, PTOS_RAM_END}, {PTOS_RAM_START, PTOS_SUPER_STACK_END}},
	};
	_Static_assert(sizeof(memory.transient) / sizeof(memory.transient[0]) >= PTOS_AES_CALLBACK_NESTING,
		"libaes must accept every active callback stack");
	for (unsigned i = 0; i < PTOS_AES_CALLBACK_NESTING; ++i) {
		const uint32_t top = ptos_task_aes_stack_top_for(owner, i);
		if (!top) break;
		memory.transient[i] = (libaes_classic_span){top - PTOS_AES_CALLBACK_STACK_BYTES, top};
	}
	return memory;
#endif
}

static int word_span(uint32_t address, uint32_t length)
{
	return !(address & 1) && ptos_guest_range(address, length);
}

enum { RSC_HEADER_BYTES = 36, RSC_TREE_OFFSET = 18, RSC_LENGTH_OFFSET = 34,
       RSC_EXTENDED = 4 };

typedef struct classic_resource {
	struct classic_resource *next;
	uint64_t allocation_id;
	uint32_t image, trees, length;
	uint16_t legacy_length;
	uint8_t owned;
	uint8_t header[RSC_HEADER_BYTES];
} classic_resource;

typedef struct classic_client {
	struct classic_client *next;
	uint32_t image, guest_global;
	uint32_t screen_buffer, screen_bytes;
	uint64_t screen_allocation;
	uint32_t empty_label;
	uint64_t empty_label_allocation;
	AESGLOBAL global;
	int waiting;
	void *owner;
	classic_resource *resources;
} classic_client;

#ifndef PARATOS_ORTHOTOS
static classic_client *clients;
#endif

static void free_resources(classic_client *client, int release_guest)
{
	while (client->resources) {
		classic_resource *resource = client->resources;
		client->resources = resource->next;
		if (release_guest && resource->owned &&
		    ptos_allocation_id(resource->image, resource->length) == resource->allocation_id)
			ptos_free(resource->image);
		classic_delete(resource);
	}
}

#ifndef PARATOS_ORTHOTOS
int ptos_aes_classic_has_clients(void)
{
	return clients != NULL;
}

void ptos_aes_classic_drop(uint32_t image)
{
	classic_client **link = &clients;
	while (*link) {
		classic_client *client = *link;
		if (client->image == image)
			client->image = 0;
		if (client->image || client->waiting || !AES(mt_appl_exit)(&client->global)) {
			link = &client->next;
			continue;
		}
		*link = client->next;
		free_resources(client, 0);
		classic_delete(client);
	}
}

void ptos_aes_classic_abandon(void *owner)
{
	classic_client **link = &clients;
	while (*link) {
		classic_client *client = *link;
		if (client->owner != owner) {
			link = &client->next;
			continue;
		}
		client->owner = NULL;
		client->image = 0;
		client->waiting = 0;
		if (!AES(mt_appl_abandon_68k)(&client->global)) {
			link = &client->next;
			continue;
		}
		*link = client->next;
		free_resources(client, 0);
		classic_delete(client);
	}
}

static classic_client *find_client(void)
{
	for (classic_client *client = clients; client; client = client->next)
		if (client->image == ptos_process)
			return client;
	return NULL;
}

int16_t ptos_aes_classic_workstation(void)
{
	classic_client *client = find_client();
	return client ? AES(mt_graf_surface_handle)(&client->global) : 0;
}

int32_t ptos_aes_classic_next_fd(int32_t after)
{
	const void *owner = ptos_task_aes_owner();
	if (!owner) return PTOS_EIHNDL;
	int32_t next = PTOS_EIHNDL;
	for (classic_client *client = clients; client; client = client->next) {
		if (client->owner != owner) continue;
		const int32_t fd = AES(mt_appl_private_fd_68k)(&client->global, after);
		if (fd >= 0 && (next < 0 || fd < next)) next = fd;
	}
	return next;
}

#endif

static int client_busy(const classic_client *client, uint16_t opcode)
{
#ifdef PARATOS_ORTHOTOS
	return client->waiting && opcode == APPL_EXIT;
#else
	const int callback = ptos_task_aes_in_callback();
	return (client->waiting && !callback) || (callback && opcode == APPL_EXIT);
#endif
}

static int call_classic(classic_client *client, void (*operation)(void *), void *argument)
{
	++client->waiting;
#ifdef PARATOS_ORTHOTOS
	operation(argument);
	--client->waiting;
#else
	ptos_task_aes_wait(operation, argument);
	--client->waiting;
	if (!client->image) {
		ptos_aes_classic_drop(0);
		return 0;
	}
#endif
	return 1;
}

typedef struct {
	AESGLOBAL *global;
	const int16_t *input;
	int16_t *output;
	int16_t message[8];
	int16_t menu[4], selection_words[4];
	char alert[256];
	uint32_t tree, text;
	uint16_t opcode;
	char *buffer, *selection;
	const char *title;
	const void *command;
	libaes_classic_memory memory;
} classic_wait;

static void wait_multi(void *argument)
{
	classic_wait *call = argument;
	const int16_t *in = call->input;
	int16_t *out = call->output;
	const uint32_t interval = (uint16_t)in[14] | ((uint32_t)(uint16_t)in[15] << 16);
	out[0] = AES(mt_evnt_multi_16)(in[0], in[1], in[2], in[3], in[4], in[5], in[6], in[7],
	                       in[8], in[9], in[10], in[11], in[12], in[13], call->message,
	                       interval, out + 1, out + 2, out + 3, out + 4, out + 5,
	                       out + 6, call->global);
}

static void run_native_call(void *argument)
{
	classic_wait *call = argument;
	const int16_t *in = call->input;
	int16_t *out = call->output;
	switch (call->opcode) {
	case EVNT_KEYBD: out[0] = AES(mt_evnt_keybd)(call->global); break;
	case EVNT_BUTTON:
		out[0] = AES(mt_evnt_button)(in[0], in[1], in[2], out + 1, out + 2, out + 3, out + 4, call->global);
		break;
	case EVNT_MOUSE:
		out[0] = AES(mt_evnt_mouse)(in[0], in[1], in[2], in[3], in[4], out + 1, out + 2, out + 3,
		                      out + 4, call->global);
		break;
	case EVNT_MESAG: out[0] = AES(mt_evnt_mesag_16)(call->message, call->global); break;
	case MENU_POPUP:
		out[0] = AES(mt_menu_popup_68k_direct)(call->tree, call->menu, in, call->selection_words,
		                           call->global, &call->memory);
		break;
	case SHEL_WRITE: out[0] = AES(mt_shel_write)(in[0], in[1], in[2], call->command, call->title, call->global); break;
	case FORM_ERROR: out[0] = AES(mt_form_error)(in[0], call->global); break;
	case APPL_READ:
	case APPL_WRITE:
		out[0] = call->opcode == APPL_READ ? AES(mt_appl_read_16)(in[0], in[1], call->buffer, call->global) :
		                                    AES(mt_appl_write_16)(in[0], in[1], call->buffer, call->global);
		break;
	case WIND_UPDATE:
		out[0] = AES(mt_wind_update)(in[0], call->global);
		break;
	case GRAF_MBOX:
		out[0] = AES(mt_graf_mbox)(in[0], in[1], in[2], in[3], in[4], in[5], call->global);
		break;
	case GRAF_GROWBOX:
	case GRAF_SHRINKBOX: {
		const GRECT small = {in[0], in[1], in[2], in[3]};
		const GRECT large = {in[4], in[5], in[6], in[7]};
		out[0] = call->opcode == GRAF_GROWBOX ? AES(mt_graf_growbox_grect)(&small, &large, call->global) :
		                                       AES(mt_graf_shrinkbox_grect)(&small, &large, call->global);
		break;
	}
	case MENU_BAR:
		out[0] = AES(mt_tree_install_68k_direct)(call->tree, MENU_BAR, in[0], call->global,
		                            &call->memory);
		break;
	case MENU_ICHECK:
	case MENU_IENABLE:
	case MENU_TNORMAL:
	case MENU_TEXT:
		out[0] = AES(mt_menu_item_68k_direct)(call->tree, call->opcode, in[0], in[1], call->text,
		                         call->global, &call->memory);
		break;
	case WIND_CREATE: out[0] = AES(mt_wind_create)(in[0], in[1], in[2], in[3], in[4], call->global); break;
	case WIND_OPEN: out[0] = AES(mt_wind_open)(in[0], in[1], in[2], in[3], in[4], call->global); break;
	case WIND_CLOSE: out[0] = AES(mt_wind_close)(in[0], call->global); break;
	case WIND_DELETE: out[0] = AES(mt_wind_delete)(in[0], call->global); break;
	case WIND_NEW: out[0] = AES(mt_wind_new)(call->global); break;
	case WIND_SET:
		if (in[1] == WF_NAME || in[1] == WF_INFO)
			out[0] = AES(mt_wind_set_str)(in[0], in[1], call->title, call->global);
		else if (in[1] == WF_NEWDESK && !in[0])
			out[0] = AES(mt_tree_install_68k_direct)(call->tree, WIND_SET, in[4], call->global,
			                            &call->memory);
		else if (in[1] != WF_NEWDESK && in[1] != WF_SCREEN)
			out[0] = AES(mt_wind_set)(in[0], in[1], in[2], in[3], in[4], in[5], call->global);
		break;
	case WIND_GET:
		out[0] = AES(mt_wind_get)(in[0], in[1], out + 1, out + 2, out + 3, out + 4, call->global);
		break;
	case FORM_DIAL:
		out[0] = AES(mt_form_dial)(in[0], in[1], in[2], in[3], in[4], in[5], in[6], in[7], in[8], call->global);
		break;
	case OBJC_DRAW: {
		const GRECT clip = {in[2], in[3], in[4], in[5]};
		out[0] = AES(mt_objc_draw_68k_direct)(call->tree, in[0], in[1], &clip, call->global, &call->memory);
		break;
	}
	case FSEL_INPUT:
	case FSEL_EXINPUT:
		out[0] = AES(mt_fsel_exinput)(call->buffer, call->selection, out + 1, call->title, call->global);
		break;
	case GRAF_RUBBOX:
		out[0] = AES(mt_graf_rubberbox)(in[0], in[1], in[2], in[3], out + 1, out + 2, call->global);
		break;
	case GRAF_DRAGBOX:
		out[0] = AES(mt_graf_dragbox)(in[0], in[1], in[2], in[3], in[4], in[5], in[6], in[7],
		                        out + 1, out + 2, call->global);
		break;
	}
}

static void publish_message(uint32_t address, classic_wait *call)
{
	if (call->message[0] == MN_SELECTED) {
		uint32_t native = ((uint32_t)(uint16_t)call->message[5] << 16) | (uint16_t)call->message[6];
		uint32_t tree = AES(mt_tree_address_68k)(MENU_BAR, (const OBJECT *)(uintptr_t)native, call->global);
		call->message[5] = tree >> 16;
		call->message[6] = tree;
		const int16_t title = call->message[3];
		if (tree && title > 0 && ptos_guest_range(tree, ((uint32_t)title + 1) * 24)) {
			/* The native menu has selected this title in its retained tree. */
			const uint32_t state = tree + (uint32_t)title * 24 + 10;
			m68k_write_memory_16(state, m68k_read_memory_16(state) | SELECTED);
		}
	}
	for (unsigned i = 0; i < 8; ++i)
		m68k_write_memory_16(address + 2 * i, call->message[i]);
}

static void wait_timer(void *argument)
{
	classic_wait *call = argument;
	const uint32_t interval = (uint16_t)call->input[0] |
	                         ((uint32_t)(uint16_t)call->input[1] << 16);
	call->output[0] = AES(mt_evnt_timer)(interval, call->global);
}

static void wait_alert(void *argument)
{
	classic_wait *call = argument;
	call->output[0] = AES(mt_form_alert)(call->input[0], call->alert, call->global);
}

static void wait_form(void *argument)
{
	classic_wait *call = argument;
	AES(mt_objc_form_68k_direct)(call->tree, call->opcode, call->input, call->output,
	                 call->global, &call->memory);
}

static void publish_global(const classic_client *client, uint32_t guest_global)
{
	m68k_write_memory_16(guest_global, client ? client->global.ap_version : 0);
	m68k_write_memory_16(guest_global + 2, client ? client->global.ap_count : 0);
	m68k_write_memory_16(guest_global + 4, client ? client->global.ap_id : -1);
	if (!client) {
		m68k_write_memory_32(guest_global + 10, 0);
		m68k_write_memory_32(guest_global + 14, 0);
		m68k_write_memory_16(guest_global + 18, 0);
	}
	m68k_write_memory_16(guest_global + 20, client ? client->global.ap_planes : 0);
	m68k_write_memory_32(guest_global + 22, 0);
	m68k_write_memory_32(guest_global + 26, 0);
}

static int16_t run_userdef(void *context, uint32_t code, const void *parmblock,
                          int16_t state, int16_t *interrupted)
{
	classic_client *client = context;
	#ifdef PARATOS_ORTHOTOS
	(void)client;
	(void)state;
	*interrupted = 0;
	return ((int16_t (__CDECL *)(const void *))(uintptr_t)code)(parmblock);
#else
	return ptos_task_aes_userdef(client->owner, client->image, code, parmblock, state, interrupted);
#endif
}

typedef struct {
	classic_wait wait;
	classic_client *client;
	uint32_t addresses[6], results[2];
	libaes_classic_span scratch;
	int dispatched;
} selector_wait;

static int16_t run_filter(void *context, uint32_t code, uint32_t path,
                          uint32_t name, uint32_t attr, int16_t *interrupted)
{
#ifdef PARATOS_ORTHOTOS
	(void)context;
	*interrupted = 0;
	return ((int16_t (__CDECL *)(uint32_t, uint32_t, uint32_t))(uintptr_t)code)(path, name, attr);
#else
	selector_wait *call = context;
	const uint32_t args[] = {paratos_htobe32(path), paratos_htobe32(name), paratos_htobe32(attr)};
	return ptos_task_aes_call(call->client->owner, call->client->image, code,
	                         args, sizeof(args), call->scratch.start, interrupted);
#endif
}

#ifdef LIBAES_FNTS_ARGS
static int16_t run_font_display(void *context, uint32_t code, uint32_t args)
{
#ifdef PARATOS_ORTHOTOS
	(void)context;
	struct font_arguments { uint8_t bytes[LIBAES_FNTS_ARGS]; };
	struct font_arguments frame;
	memcpy(&frame, (const void *)(uintptr_t)args, sizeof(frame));
	((void (__CDECL *)(struct font_arguments))(uintptr_t)code)(frame);
	return 1;
#else
	selector_wait *call = context;
	int16_t interrupted = 0;
	ptos_task_aes_call(call->client->owner, call->client->image, code,
	                  (const void *)(uintptr_t)args, LIBAES_FNTS_ARGS,
	                  call->scratch.start, &interrupted);
	return !interrupted;
#endif
}

#endif

static void wait_selector(void *argument)
{
	selector_wait *call = argument;
	classic_wait *wait = &call->wait;
#ifdef LIBAES_FNTS_ARGS
	if (wait->opcode >= FNTS_CREATE && wait->opcode <= FNTS_DO) {
		call->dispatched = AES(mt_fnts_68k_direct)(wait->opcode, wait->input, wait->output,
		                                      call->addresses, call->results, wait->global,
		                                      &wait->memory, call->scratch, run_font_display, call);
		return;
	}
#endif
	call->dispatched = AES(mt_fslx_68k_direct)(wait->opcode, wait->input, wait->output,
	                                      call->addresses, call->results, wait->global,
	                                      &wait->memory, call->scratch, run_filter, call);
}

static int16_t init_client(uint32_t global, classic_client *client, classic_client **head,
                           uint32_t image, const AES_PRG_LAUNCH *native_launch)
{
	if (client) {
		if (client->guest_global != global || client->waiting)
			return -1;
		publish_global(client, global);
		return client->global.ap_id;
	}
	const AES_PRG_LAUNCH *launch = native_launch;
#ifndef PARATOS_ORTHOTOS
	ptos_aes_classic_drop(0);
	if (!ptos_guest_range(image, BP_TAIL + 128))
		return -1;
	uint32_t length, accessory;
	const char *command = ptos_aes_launch_command(image, &length, &accessory);
	uint32_t env = m68k_read_memory_32(image + BP_ENV);
	if (!command || !ptos_guest_range(env, length))
		return -1;

	const AES_PRG_LAUNCH emulated_launch = {
		command, (const char *)(uintptr_t)(image + BP_TAIL),
		(const char *)(uintptr_t)env, length, accessory,
	};
	launch = &emulated_launch;
#endif
	client = classic_new(sizeof(*client));
	if (!client)
		return -1;
	const int16_t id = AES(mt_appl_init_68k)(&client->global, launch);
	if (id <= 0) {
		classic_delete(client);
		return id;
	}
	client->image = image;
	client->guest_global = global;
#ifndef PARATOS_ORTHOTOS
	client->owner = ptos_task_aes_owner();
#endif
	AES(mt_userdef_68k)(run_userdef, client, &client->global);
	AES(mt_fslx_enable_68k)(&client->global);
#ifdef LIBAES_FNTS_ARGS
	AES(mt_fnts_enable_68k)(&client->global);
#endif
	client->next = *head;
	*head = client;
	publish_global(client, global);
	return id;
}

static int16_t exit_client(classic_client *client, classic_client **head)
{
	if (!AES(mt_appl_exit)(&client->global))
		return 0;
	classic_client **link = head;
	while (*link != client)
		link = &(*link)->next;
	*link = client->next;
	free_resources(client, 1);
	if (client->screen_buffer && ptos_allocation_id(client->screen_buffer, client->screen_bytes) ==
	                             client->screen_allocation)
		ptos_free(client->screen_buffer);
	if (client->empty_label && ptos_allocation_id(client->empty_label, 1) == client->empty_label_allocation)
		ptos_free(client->empty_label);
	publish_global(NULL, client->guest_global);
	classic_delete(client);
	return 1;
}
static uint32_t guest_screen_buffer(classic_client *client, uint32_t bytes)
{
	if (!bytes || bytes > INT32_MAX)
		return 0;
	const int valid = client->screen_buffer &&
	                  ptos_allocation_id(client->screen_buffer, client->screen_bytes) == client->screen_allocation;
	if (valid && client->screen_bytes >= bytes)
		return client->screen_buffer;
	const int32_t address = ptos_alloc(bytes);
	if (address <= 0)
		return 0;
	if (valid) ptos_free(client->screen_buffer);
	client->screen_buffer = (uint32_t)address;
	client->screen_bytes = bytes;
	client->screen_allocation = ptos_allocation_id(client->screen_buffer, bytes);
	return client->screen_buffer;
}

static uint32_t guest_window_label(classic_client *client, uint32_t label)
{
	if (ptos_guest_range(label, 1)) return label;
	if (!client->empty_label ||
	    ptos_allocation_id(client->empty_label, 1) != client->empty_label_allocation) {
		const int32_t address = ptos_alloc(1);
		if (address <= 0) return 0;
		client->empty_label = (uint32_t)address;
		client->empty_label_allocation = ptos_allocation_id(client->empty_label, 1);
	}
	m68k_write_memory_8(client->empty_label, 0);
	return client->empty_label;
}

static void publish_resource(classic_client *client, const classic_resource *resource)
{
	uint32_t global = client->guest_global;
	m68k_write_memory_32(global + 10, resource ? resource->trees : 0);
	m68k_write_memory_32(global + 14, resource ? resource->image : 0);
	m68k_write_memory_16(global + 18, resource ? resource->legacy_length : 0);
}

static int fix_resource(classic_client *client, uint32_t image, uint32_t file_bytes)
{
	if (!word_span(image, RSC_HEADER_BYTES))
		return 0;
	const uint16_t ordinary = m68k_read_memory_16(image + RSC_LENGTH_OFFSET);
	uint32_t length = ordinary;
	if (length < RSC_HEADER_BYTES)
		return 0;
	if (m68k_read_memory_16(image) & RSC_EXTENDED) {
		if ((length & 1) || !ptos_allocation_id(image, length + 4))
			return 0;
		const uint32_t extended = m68k_read_memory_32(image + length);
		if (extended < length + 12)
			return 0;
		length = extended;
	}
	if (file_bytes && length != file_bytes)
		return 0;
	const uint64_t allocation = ptos_allocation_id(image, length);
	if (!allocation || length > INT32_MAX / 2)
		return 0;

	for (const classic_resource *r = client->resources; r; r = r->next)
		if (r->image == image && r->allocation_id == allocation)
			return 0;

	VDI_DISPLAY_METRICS display;
	if (AES(vdi_display_metrics)(&display))
		return 0;
	const libaes_classic_metrics metrics = {
		display.width, display.height, display.cell_width, display.cell_height,
	};
	const void *original = (const void *)(uintptr_t)image;
	uint8_t *scratch = classic_new((size_t)length * 2);
	classic_resource *resource = classic_new(sizeof(*resource));
	int ok = scratch && resource &&
	         AES(mt_rsrc_fix_68k)(original, scratch, scratch + length, length, image, &metrics);
	if (ok) {
		resource->allocation_id = allocation;
		resource->image = image;
		resource->length = length;
		resource->legacy_length = length <= UINT16_MAX ? length : ordinary;
		resource->trees = image + m68k_read_memory_16(image + RSC_TREE_OFFSET);
		resource->owned = file_bytes != 0;
		memcpy(resource->header, original, sizeof(resource->header));
		memcpy((void *)(uintptr_t)image, scratch, length);
		resource->next = client->resources;
		client->resources = resource;
		publish_resource(client, resource);
	} else {
		classic_delete(resource);
	}
	classic_delete(scratch);
	return ok;
}

static const char *guest_text(uint32_t address, unsigned limit)
{
	if (!address || limit > UINT32_MAX - address)
		return NULL;
	for (unsigned i = 0; i < limit; ++i) {
		if (!ptos_guest_range(address + i, 1))
			return NULL;
		if (!m68k_read_memory_8(address + i) && ptos_guest_range(address, i + 1))
			return (const char *)(uintptr_t)address;
	}
	return NULL;
}

static int load_resource(classic_client *client, uint32_t address)
{
	char path[PTOS_PATH_MAX];
	const char *name = guest_text(address, sizeof(path));
	if (!name || !*name)
		return 0;
	strcpy(path, name);
	if (!AES(mt_shel_find)(path, &client->global))
		return 0;
	int32_t fd = classic_open(path);
	if (fd < 0)
		return 0;
	int32_t length = classic_seek(fd, 0, 2);
	int32_t image = 0;
	uint32_t used = 0;
	if (length >= RSC_HEADER_BYTES && (uint32_t)length < CLASSIC_RESOURCE_LIMIT &&
	    classic_seek(fd, 0, 0) == 0) {
		image = ptos_alloc(length);
		if (image > 0) {
			while (used < (uint32_t)length) {
				const uint32_t left = (uint32_t)length - used;
				int32_t n = classic_read(fd, (uint32_t)image + used, left);
				if (n <= 0 || (uint32_t)n > left)
					break;
				used += n;
			}
		}
	}
	const int32_t closed = classic_close(fd);
	if (image <= 0)
		return 0;
	if (closed >= 0 && used == (uint32_t)length &&
	    fix_resource(client, image, length))
		return 1;
	ptos_free(image);
	return 0;
}

static classic_resource **selected_resource(classic_client *client, int tree)
{
	uint32_t selected = m68k_read_memory_32(client->guest_global + (tree ? 10 : 14));
	classic_resource **link = &client->resources;
	while (*link) {
		classic_resource *r = *link;
		if (ptos_allocation_id(r->image, r->length) != r->allocation_id) {
			*link = r->next;
			classic_delete(r);
		} else if (selected == (tree ? r->trees : r->image)) {
			break;
		} else {
			link = &r->next;
		}
	}
	return link;
}

static int release_resource(classic_client *client)
{
	classic_resource **link = selected_resource(client, 0);
	classic_resource *r = *link;
	if (!r)
		return 0;
	if (r->owned && ptos_free(r->image) < 0)
		return 0;
	*link = r->next;
	classic_delete(r);
	publish_resource(client, NULL);
	return 1;
}

static int resource_address(classic_client *client, int16_t type, int16_t index,
                            uint32_t *value, int slot_only)
{
	const classic_resource *r = *selected_resource(client, type == R_TREE);
	if (!r)
		return 0;
	const void *image = (const void *)(uintptr_t)r->image;
	if (memcmp(image, r->header, sizeof(r->header)))
		return 0;
	return AES(mt_rsrc_addr_68k)(image, r->length, r->image, type, index, value, slot_only);
}

static const char *guest_environment(uint32_t address)
{
#ifdef PARATOS_ORTHOTOS
	const uint32_t limit = 32768;
#else
	const uint32_t available = ptos_guest_bytes(address);
	const uint32_t limit = available > 32768 ? 32768 : available;
#endif
	const char *environment = (const char *)(uintptr_t)address;
	for (uint32_t i = 1; i < limit; ++i) {
#ifdef PARATOS_ORTHOTOS
		if (!ptos_guest_range(address, i + 1)) return NULL;
#endif
		if (!environment[i - 1] && !environment[i])
			return environment;
	}
	return NULL;
}

static int shell_command(const int16_t *input, uint32_t command, uint32_t tail,
                         classic_wait *call, SHELW *extended, uint16_t *message)
{
	const uint16_t mode = (uint16_t)input[0] & 0xff;
	const uint16_t flags = (uint16_t)input[0] & 0xff00;
	if (flags & ~(SW_DEFDIR | SW_ENVIRON))
		return 0;
	if (mode == SWM_AESMSG || mode == SWM_BROADCAST) {
		if (flags || !word_span(command, 16))
			return 0;
		if (mode == SWM_BROADCAST) {
			call->command = (const void *)(uintptr_t)command;
		} else {
			for (unsigned i = 0; i < 8; ++i)
				message[i] = m68k_read_memory_16(command + i * 2);
			call->command = message;
		}
		return 1;
	}
	if (mode != SWM_LAUNCH && mode != SWM_LAUNCHNOW && mode != SWM_LAUNCHACC)
		return !flags;
	if (flags) {
		if (!word_span(command, 24))
			return 0;
		const uint32_t directory = m68k_read_memory_32(command + 12);
		const uint32_t environment = m68k_read_memory_32(command + 16);
		if ((flags & SW_DEFDIR) && directory &&
		    !(extended->defdir = (char *)guest_text(directory, 260)))
			return 0;
		if ((flags & SW_ENVIRON) && environment &&
		    !(extended->env = (char *)guest_environment(environment)))
			return 0;
		command = m68k_read_memory_32(command);
	}
	const char *program = guest_text(command, 260);
	if (!program || !ptos_guest_range(tail, 1))
		return 0;
	const unsigned length = m68k_read_memory_8(tail);
	if (length == 127 && mode != SWM_LAUNCHNOW && input[2] == CL_PARSE) {
		if (!guest_text(tail + 1, PEXECVE_ARG_MAX))
			return 0;
	} else if (length > 126 || !ptos_guest_range(tail, 1 + length)) {
		return 0;
	}
	extended->newcmd = (char *)program;
	call->command = flags ? (const void *)extended : program;
	call->title = (const char *)(uintptr_t)tail;
	return 1;
}

static int dispatch(uint32_t pb, int32_t *status, classic_client *client,
                    classic_client **head, uint32_t image, const AES_PRG_LAUNCH *launch)
{
	*status = PTOS_EIMBA;
	if (!word_span(pb, AESPB_BYTES))
		return 1;
	uint32_t control = m68k_read_memory_32(pb + AESPB_CONTROL);
	if (!word_span(control, 10))
		return 1;
	uint16_t opcode = m68k_read_memory_16(control);
	AES_TRACE("ParaTos AES image=%08lx app=%d opcode=%u enter",
	          (unsigned long)image, client ? client->global.ap_id : -1, opcode);
	unsigned input_count, output_count = 1, address_count = 1, address_outputs = 0;
	int layout = 0;
	switch (opcode) {
	case OBJC_ADD:
	case OBJC_ORDER:
	case MENU_ICHECK:
	case MENU_IENABLE: input_count = 2; break;
	case OBJC_DELETE: input_count = 1; break;
	case OBJC_OFFSET: input_count = 1; output_count = 3; break;
	case OBJC_FIND: input_count = 4; break;
	case OBJC_CHANGE: input_count = 8; break;
	case RSRC_OBFIX: input_count = 1; layout = 1; break;
	case FORM_CENTER: input_count = 0; output_count = 5; layout = 1; break;
	case APPL_READ:
	case APPL_WRITE:
		input_count = 2; break;
	case 129: /* appl_control */
		input_count = 2; break;
	case EVNT_DCLICK:
		input_count = 2; address_count = 0; break;
	case OBJC_SYSVAR:
		input_count = 4; output_count = 3; address_count = 0; break;
	case SCRP_READ:
	case SCRP_WRITE:
	case SHEL_FIND:
		input_count = 0; break;
	case SHEL_WRITE:
		input_count = 3; address_count = 2; break;
	case SHEL_READ:
	case SHEL_RDEF:
	case SHEL_WDEF:
		input_count = 0; address_count = 2; break;
	case SHEL_GET:
	case SHEL_PUT:
		input_count = 1; break;
#ifdef LIBAES_FNTS_ARGS
	case FNTS_CREATE:
		input_count = 4; output_count = 0; address_count = 2; address_outputs = 1; break;
	case FNTS_DELETE:
		input_count = 1; break;
	case FNTS_OPEN:
		input_count = 9; break;
	case FNTS_CLOSE:
		input_count = 0; output_count = 3; break;
	case FNTS_GET:
	case FNTS_SET_OP: {
		const uint32_t sub_in = m68k_read_memory_32(pb + AESPB_INTIN);
		if (!m68k_read_memory_16(control + 2) || !word_span(sub_in, 2)) {
			*status = PTOS_EIMBA;
			return 1;
		}
		const uint16_t sub = m68k_read_memory_16(sub_in);
		if (opcode == FNTS_GET && sub <= 3) {
			input_count = sub == 1 ? 4 : 3;
			output_count = sub == 1 ? 2 : sub == 3 ? 3 : 1;
			address_count = sub == 2 ? 4 : 1;
		} else if (opcode == FNTS_SET_OP && sub <= 2) {
			input_count = sub == 2 ? 8 : 1;
			output_count = sub == 1 ? 0 : 1;
			address_count = sub == 0 ? 2 : 1;
		} else {
			*status = PTOS_ENOSYS;
			return 1;
		}
		break;
	}
	case FNTS_EVNT:
		input_count = 0; output_count = 9; address_count = 2; break;
	case FNTS_DO:
		input_count = 7; output_count = 8; break;
#endif
	case FSLX_OPEN:
		input_count = 6; address_count = 6; address_outputs = 1; break;
	case FSLX_CLOSE:
		input_count = 0; break;
	case FSLX_GETNXTFILE:
		input_count = 0; address_count = 2; break;
	case FSLX_EVNT:
		input_count = 0; output_count = 4; address_count = 4; address_outputs = 1; break;
	case FSLX_DO:
		input_count = 4; output_count = 4; address_count = 6; address_outputs = 2; break;
	case FSLX_SET_FLAGS:
		input_count = 2; output_count = 2; address_count = 0; break;
	case FSEL_INPUT:
	case FSEL_EXINPUT:
		input_count = 0; output_count = 2; address_count = opcode == FSEL_INPUT ? 2 : 3; break;
	case GRAF_RUBBOX:
	case GRAF_DRAGBOX:
		input_count = opcode == GRAF_RUBBOX ? 4 : 8; output_count = 3; address_count = 0; break;
	case GRAF_MBOX:
	case GRAF_GROWBOX:
	case GRAF_SHRINKBOX:
		input_count = opcode == GRAF_MBOX ? 6 : 8; address_count = 0; break;
	case MENU_BAR:
		input_count = 1; break;
	case MENU_TNORMAL:
		input_count = 2; break;
	case MENU_TEXT:
		input_count = 1; address_count = 2; break;
	case MENU_POPUP:
		input_count = 2; address_count = 2; break;
	case GRAF_WATCHBOX:
		input_count = 4; break;
	case GRAF_SLIDEBOX:
		input_count = 3; break;
	case EVNT_KEYBD:
		input_count = 0; address_count = 0; break;
	case EVNT_BUTTON:
		input_count = 3; output_count = 5; address_count = 0; break;
	case EVNT_MOUSE:
		input_count = 5; output_count = 5; address_count = 0; break;
	case EVNT_MESAG:
		input_count = 0; break;
	case FORM_ERROR:
		input_count = 1; address_count = 0; break;
	case EVNT_TIMER:
		input_count = 2; address_count = 0; break;
	case EVNT_MULTI:
		input_count = 16; output_count = 7; break;
	case FORM_ALERT:
	case FORM_DO:
		input_count = 1; break;
	case OBJC_EDIT:
		input_count = 4; output_count = 2; break;
	case FORM_KEYBD:
		input_count = 3; output_count = 3; break;
	case FORM_BUTTON:
		input_count = 2; output_count = 2; break;
	case APPL_FIND:
		input_count = 0; break;
	case 18: /* appl_search */
		input_count = 1; output_count = 3; break;
	case GRAF_MOUSE:
	case MENU_REGISTER:
		input_count = 1; break;
	case SHEL_ENVRN:
		input_count = 0; address_count = 2; break;
	case WIND_CREATE:
	case WIND_OPEN:
		input_count = 5; address_count = 0; break;
	case WIND_CLOSE:
	case WIND_DELETE:
		input_count = 1; address_count = 0; break;
	case WIND_FIND:
		input_count = 2; address_count = 0; break;
	case WIND_SET:
		input_count = 6; address_count = 0; break;
	case WIND_NEW:
		input_count = 0; output_count = 0; address_count = 0; break;
	case GRAF_MKSTATE:
		input_count = 0; output_count = 5; address_count = 0; break;
	case WIND_GET:
		input_count = 2; output_count = 5; address_count = 0; break;
	case WIND_CALC:
		input_count = 6; output_count = 5; address_count = 0; break;
	case OBJC_DRAW:
		input_count = 6; break;
	case FORM_DIAL:
		input_count = 9; address_count = 0; break;
	case WIND_UPDATE:
		input_count = 1; address_count = 0; break;
	case RSRC_LOAD:
	case 115: /* rsrc_rcfix */
		input_count = 0; break;
	case RSRC_FREE:
		input_count = 0; address_count = 0; break;
	case RSRC_GADDR:
		input_count = 2; address_count = 0; address_outputs = 1; break;
	case RSRC_SADDR:
		input_count = 2; break;
	case APPL_INIT:
	case APPL_YIELD:
	case APPL_EXIT:
		input_count = 0; address_count = 0; break;
	case APPL_GETINFO:
		input_count = 1; output_count = 5; address_count = 0; break;
	case GRAF_HANDLE:
		input_count = 0; output_count = 5; address_count = 0; break;
	default:
		*status = PTOS_ENOSYS;
		return 0;
	}

	uint32_t global = m68k_read_memory_32(pb + AESPB_GLOBAL);
	uint32_t intin = m68k_read_memory_32(pb + AESPB_INTIN);
	uint32_t intout = m68k_read_memory_32(pb + AESPB_INTOUT);
	uint32_t addrin = m68k_read_memory_32(pb + AESPB_ADDRIN);
	uint32_t addrout = m68k_read_memory_32(pb + AESPB_ADDROUT);
	unsigned inputs = m68k_read_memory_16(control + 2);
	unsigned outputs = m68k_read_memory_16(control + 4);
	unsigned addresses = m68k_read_memory_16(control + 6);
	unsigned declared_results = m68k_read_memory_16(control + 8);
#ifdef LIBAES_FNTS_ARGS
	const int font = opcode >= FNTS_CREATE && opcode <= FNTS_DO;
#else
	const int font = 0;
#endif
	const int selector = font || (opcode >= FSLX_OPEN && opcode <= FSLX_SET_FLAGS);
	/* Traditional rsrc_gaddr bindings sometimes declare zero results. */
	if (opcode == RSRC_GADDR && !declared_results) declared_results = 1;
	if (inputs < input_count || inputs > 16 || outputs < output_count || outputs > (font ? output_count : 7) ||
	    addresses < address_count || addresses > (selector ? address_count : 3) ||
	    declared_results != address_outputs) {
		AES_TRACE("ParaTos AES opcode=%u rejected counts intin=%u intout=%u addrin=%u addrout=%u",
		          opcode, inputs, outputs, addresses, declared_results);
		*status = PTOS_ENOSYS;
		return 1;
	}
	if (!word_span(global, AESGLOBAL_BYTES) ||
	    (inputs ? !word_span(intin, inputs * 2) : (intin & 1)) ||
	    (outputs ? !word_span(intout, outputs * 2) : (intout & 1)) ||
	    (addresses ? !word_span(addrin, addresses * 4) : (addrin & 1)) ||
	    (address_outputs ? !word_span(addrout, address_outputs * 4) : (addrout & 1)))
		return 1;

	uint32_t results[2] = {0};
	int16_t input[16] = {0};
	int16_t output[9] = {0};
	for (unsigned i = 0; i < input_count; ++i)
		input[i] = (int16_t)m68k_read_memory_16(intin + i * 2);
	if (opcode == APPL_INIT) {
		if (!client)
			publish_global(NULL, global);
		output[0] = init_client(global, client, head, image, launch);
		goto publish;
	}
	if (!client || client->guest_global != global || client_busy(client, opcode)) {
		AES_TRACE("ParaTos AES opcode=%u rejected client context", opcode);
		*status = PTOS_ENOSYS;
		return 1;
	}
	if (selector) {
		selector_wait call = {
			.wait = {.global = &client->global, .input = input, .output = output,
			         .opcode = opcode, .memory = classic_memory(client->owner)},
			.client = client,
		};
		for (unsigned i = 0; i < address_count; ++i)
			call.addresses[i] = m68k_read_memory_32(addrin + i * 4);
#ifdef PARATOS_ORTHOTOS
		_Alignas(2) uint8_t scratch[LIBAES_FSLX_SCRATCH];
		call.scratch = (libaes_classic_span){(uintptr_t)scratch, (uintptr_t)scratch + sizeof(scratch)};
#else
		/* libaes owns the payload. Reserve the high end of the next
		 * callback slot so nesting cannot overwrite live arguments. */
		_Static_assert(LIBAES_FSLX_SCRATCH + 18 < PTOS_AES_CALLBACK_STACK_BYTES, "callback frame");
		uint32_t scratch_bytes = LIBAES_FSLX_SCRATCH;
#ifdef LIBAES_FNTS_ARGS
		_Static_assert(LIBAES_FNTS_SCRATCH + LIBAES_FNTS_ARGS + 6 < PTOS_AES_CALLBACK_STACK_BYTES,
		               "font callback frame");
		if (font) scratch_bytes = LIBAES_FNTS_SCRATCH;
#endif
		uint32_t top = ptos_task_aes_next_stack_top(client->owner);
		if (top) {
			call.scratch = (libaes_classic_span){top - scratch_bytes, top};
			for (unsigned i = 0; i < PTOS_AES_CALLBACK_NESTING; ++i) {
				if (call.wait.memory.transient[i].end) continue;
				call.wait.memory.transient[i] = call.scratch;
				break;
			}
		}
#endif
		if (!call_classic(client, wait_selector, &call))
			return 1;
		if (!call.dispatched) return 1;
		for (unsigned i = 0; i < address_outputs; ++i) results[i] = call.results[i];
		goto publish;
	}
	if (opcode >= EVNT_KEYBD && opcode <= EVNT_MULTI &&
	    !AES(mt_evnt_prepare_68k)(&client->global))
		goto publish;
	switch (opcode) {
	case APPL_YIELD:
		output[0] = AES(mt_appl_yield)(&client->global);
		goto publish;
	case EVNT_DCLICK:
		output[0] = AES(mt_evnt_dclick)(input[0], input[1], &client->global);
		goto publish;
	case OBJC_SYSVAR:
		output[0] = AES(mt_objc_sysvar)(input[0], input[1], input[2], input[3],
		                            output + 1, output + 2, &client->global);
		goto publish;
	case SCRP_READ: {
		const uint32_t buffer = m68k_read_memory_32(addrin);
		if (!ptos_guest_range(buffer, 128))
			return 1;
		output[0] = AES(mt_scrp_read)((char *)(uintptr_t)buffer, &client->global);
		goto publish;
	}
	case SCRP_WRITE: {
		const char *path = guest_text(m68k_read_memory_32(addrin), 256);
		if (!path)
			return 1;
		output[0] = AES(mt_scrp_write)(path, &client->global);
		goto publish;
	}
	case SHEL_GET:
	case SHEL_PUT: {
		const uint32_t buffer = m68k_read_memory_32(addrin);
		if (input[0] > 0 && !ptos_guest_range(buffer, input[0]))
			return 1;
		char *pointer = (char *)(uintptr_t)buffer;
		output[0] = opcode == SHEL_GET ? AES(mt_shel_get)(pointer, input[0], &client->global) :
		                               AES(mt_shel_put)(pointer, input[0], &client->global);
		goto publish;
	}
	case SHEL_FIND: {
		char staged[260];
		const uint32_t address = m68k_read_memory_32(addrin);
		const char *path = guest_text(address, MAXPATHLEN);
		if (!path || !ptos_guest_range(address, MAXPATHLEN))
			return 1;
		strcpy(staged, path);
		if (AES(mt_shel_find)(staged, &client->global) && strlen(staged) < MAXPATHLEN) {
			strcpy((char *)(uintptr_t)address, staged);
			output[0] = 1;
		}
		goto publish;
	}
	case SHEL_READ: {
		char command[260], tail[128];
		const uint32_t first = m68k_read_memory_32(addrin);
		const uint32_t second = m68k_read_memory_32(addrin + 4);
		if (!ptos_guest_range(first, MAXPATHLEN) || !ptos_guest_range(second, sizeof(tail)))
			return 1;
		if (AES(mt_shel_read)(command, tail, &client->global) && strlen(command) < MAXPATHLEN) {
			strcpy((char *)(uintptr_t)first, command);
			memcpy((void *)(uintptr_t)second, tail, sizeof(tail));
			output[0] = 1;
		}
		goto publish;
	}
	case SHEL_RDEF:
	case SHEL_WDEF: {
		const uint32_t first = m68k_read_memory_32(addrin);
		const uint32_t second = m68k_read_memory_32(addrin + 4);
		if (opcode == SHEL_RDEF) {
			if (!ptos_guest_range(first, LEN_ZFNAME) || !ptos_guest_range(second, LEN_ZPATH))
				return 1;
			AES(mt_shel_rdef)((char *)(uintptr_t)first, (char *)(uintptr_t)second, &client->global);
		} else {
			const char *command = guest_text(first, LEN_ZFNAME);
			const char *directory = guest_text(second, LEN_ZPATH);
			if (!command || !directory)
				return 1;
			AES(mt_shel_wdef)(command, directory, &client->global);
		}
		output[0] = 1;
		goto publish;
	}
	case MENU_POPUP: {
		enum { MENU_BYTES = 12 };
		const uint32_t menu = m68k_read_memory_32(addrin);
		const uint32_t result = m68k_read_memory_32(addrin + 4);
		if (!word_span(menu, MENU_BYTES) || !word_span(result, MENU_BYTES))
			return 1;
		classic_wait call = {.global = &client->global, .input = input, .output = output,
		                     .opcode = opcode, .tree = m68k_read_memory_32(menu), .memory = classic_memory(client->owner)};
		for (unsigned i = 0; i < 4; ++i)
			call.menu[i] = m68k_read_memory_16(menu + 4 + 2 * i);
		if (!call_classic(client, run_native_call, &call))
			return 1;
		if (output[0]) {
			m68k_write_memory_32(result, call.tree);
			for (unsigned i = 0; i < 4; ++i)
				m68k_write_memory_16(result + 4 + 2 * i, call.selection_words[i]);
		}
		goto publish;
	}
	case EVNT_KEYBD:
	case EVNT_BUTTON:
	case EVNT_MOUSE:
	case EVNT_MESAG:
	case APPL_READ:
	case APPL_WRITE:
	case GRAF_MBOX:
	case GRAF_GROWBOX:
	case GRAF_SHRINKBOX:
	case MENU_BAR:
	case MENU_ICHECK:
	case MENU_IENABLE:
	case MENU_TNORMAL:
	case MENU_TEXT:
	case WIND_CREATE:
	case WIND_OPEN:
	case WIND_CLOSE:
	case WIND_DELETE:
	case WIND_NEW:
	case WIND_SET:
	case WIND_GET:
	case WIND_UPDATE:
	case FORM_DIAL:
	case OBJC_DRAW:
	case SHEL_WRITE:
	case FSEL_INPUT:
	case FSEL_EXINPUT:
	case GRAF_RUBBOX:
	case GRAF_DRAGBOX:
	case FORM_ERROR: {
		const uint32_t message = opcode == EVNT_MESAG ? m68k_read_memory_32(addrin) : 0;
		if (opcode == EVNT_MESAG && !word_span(message, 16))
			return 1;
		classic_wait call = {.global = &client->global, .input = input, .output = output,
		                     .opcode = opcode, .memory = classic_memory(client->owner)};
		SHELW extended = {0};
		uint16_t shell_message[8];
		if (opcode == SHEL_WRITE) {
			if (!shell_command(input, m68k_read_memory_32(addrin), m68k_read_memory_32(addrin + 4),
			                   &call, &extended, shell_message))
				return 1;
		} else if (opcode == OBJC_DRAW || opcode == MENU_BAR || opcode == MENU_ICHECK ||
		           opcode == MENU_IENABLE || opcode == MENU_TNORMAL || opcode == MENU_TEXT) {
			call.tree = m68k_read_memory_32(addrin);
			if (opcode == MENU_BAR)
				AES_TRACE("ParaTos AES menu_bar show=%d tree=%08lx",
				          input[0], (unsigned long)call.tree);
			if (opcode == MENU_TEXT)
				call.text = m68k_read_memory_32(addrin + 4);
		} else if (opcode == WIND_SET) {
			call.tree = ((uint32_t)(uint16_t)input[2] << 16) | (uint16_t)input[3];
			if ((input[1] == WF_NAME || input[1] == WF_INFO) &&
			    !(call.title = guest_text(call.tree, 256)))
				return 1;
		} else if (opcode == WIND_GET && (input[1] == WF_COLOR || input[1] == WF_DCOLOR)) {
			if (inputs < 3)
				return 1;
			output[1] = (int16_t)m68k_read_memory_16(intin + 4);
		} else if (opcode == APPL_READ || opcode == APPL_WRITE) {
			const uint32_t address = m68k_read_memory_32(addrin);
			if (input[1] < 0 || (input[1] && !ptos_guest_range(address, input[1])))
				return 1;
			call.buffer = (char *)(uintptr_t)address;
		} else if (opcode == FSEL_INPUT || opcode == FSEL_EXINPUT) {
			const uint32_t path = m68k_read_memory_32(addrin);
			const uint32_t selection = m68k_read_memory_32(addrin + 4);
			const uint32_t title = opcode == FSEL_EXINPUT ? m68k_read_memory_32(addrin + 8) : 0;
			if (!ptos_guest_range(path, MAXPATHLEN) || !ptos_guest_range(selection, LEN_ZFNAME) ||
			    !guest_text(path, MAXPATHLEN) || !guest_text(selection, LEN_ZFNAME) ||
			    (title && !(call.title = guest_text(title, 128))))
				return 1;
			call.buffer = (char *)(uintptr_t)path;
			call.selection = (char *)(uintptr_t)selection;
		}
		if (!call_classic(client, run_native_call, &call))
			return 1;
		if (opcode == EVNT_MESAG && output[0]) {
			publish_message(message, &call);
			AES_TRACE("ParaTos AES evnt_mesag message=%d", call.message[0]);
		}
		if (opcode == WIND_GET && output[0]) {
			if (input[1] == WF_SCREEN) {
				const uint32_t bytes = ((uint32_t)(uint16_t)output[3] << 16) | (uint16_t)output[4];
				const uint32_t address = guest_screen_buffer(client, bytes);
				output[0] = address != 0;
				output[1] = address >> 16;
				output[2] = address;
			} else if (input[1] == WF_NEWDESK) {
				const uint32_t native = ((uint32_t)(uint16_t)output[1] << 16) | (uint16_t)output[2];
				const uint32_t guest = AES(mt_tree_address_68k)(WIND_SET, (const OBJECT *)(uintptr_t)native,
				                                           &client->global);
				output[1] = guest >> 16;
				output[2] = guest;
				if (native && !guest) output[0] = 0;
			} else if (input[1] == WF_NAME || input[1] == WF_INFO) {
				const uint32_t native = ((uint32_t)(uint16_t)output[1] << 16) | (uint16_t)output[2];
				const uint32_t guest = guest_window_label(client, native);
				output[0] = guest != 0;
				output[1] = guest >> 16;
				output[2] = guest;
			}
		}
		goto publish;
	}
	case EVNT_TIMER: {
		classic_wait call = {.global = &client->global, .input = input, .output = output};
		if (!call_classic(client, wait_timer, &call))
			return 1;
		goto publish;
	}
	case EVNT_MULTI: {
		const uint32_t message = m68k_read_memory_32(addrin);
		if ((input[0] & MU_MESAG) && !word_span(message, 16))
			return 1;
		classic_wait call = {.global = &client->global, .input = input, .output = output};
		AES_TRACE("ParaTos AES evnt_multi wait mask=%04x", (unsigned)(uint16_t)input[0]);
		if (!call_classic(client, wait_multi, &call))
			return 1;
		if ((output[0] & MU_MESAG) && word_span(message, 16))
			publish_message(message, &call);
		AES_TRACE("ParaTos AES evnt_multi events=%04x key=%04x message=%d",
		          (unsigned)(uint16_t)output[0], (unsigned)(uint16_t)output[5],
		          output[0] & MU_MESAG ? call.message[0] : -1);
		goto publish;
	}
	case OBJC_CHANGE:
		if (!input[7]) break;
		/* Redraw through the native object-change path. */
		/* fall through */
	case GRAF_WATCHBOX:
	case GRAF_SLIDEBOX:
	case FORM_DO:
	case FORM_KEYBD:
	case FORM_BUTTON:
	case OBJC_EDIT: {
		classic_wait call = {.global = &client->global, .input = input, .output = output,
		                     .tree = m68k_read_memory_32(addrin), .opcode = opcode, .memory = classic_memory(client->owner)};
		if (!call_classic(client, wait_form, &call))
			return 1;
		goto publish;
	}
	case FORM_ALERT: {
		const char *alert = guest_text(m68k_read_memory_32(addrin), 256);
		if (!alert)
			return 1;
		classic_wait call = {.global = &client->global, .input = input, .output = output};
		strcpy(call.alert, alert);
		if (!call_classic(client, wait_alert, &call))
			return 1;
		goto publish;
	}
	case 129: { /* appl_control */
		const uint32_t destination = m68k_read_memory_32(addrin);
		short info = 0;
		if (destination && !word_span(destination, 2))
			return 1;
		output[0] = AES(mt_appl_control)(input[0], input[1], destination ? &info : NULL, &client->global);
		if (destination && input[1] == APC_INFO && output[0])
			m68k_write_memory_16(destination, info);
		goto publish;
	}
	case APPL_FIND: {
		const uint32_t name = m68k_read_memory_32(addrin);
		const char *value = (const char *)(uintptr_t)name;
		char label[9] = {0};
		if ((name >> 16) && (name >> 16) < 0xfffe) {
			for (unsigned i = 0; i < sizeof(label) - 1; ++i) {
				if (!ptos_guest_range(name + i, 1)) {
					output[0] = -1;
					goto publish;
				}
				const char c = m68k_read_memory_8(name + i);
				if (!c || c == '.') break;
				label[i] = c;
			}
			value = label;
		}
		output[0] = AES(mt_appl_find)(value, &client->global);
		goto publish;
	}
	case 18: { /* appl_search */
		const uint32_t name = m68k_read_memory_32(addrin);
		if (!ptos_guest_range(name, 9))
			return 1;
		output[0] = AES(mt_appl_search)(input[0], (char *)(uintptr_t)name,
		                           output + 1, output + 2, &client->global);
		goto publish;
	}
	case GRAF_MOUSE: {
		MFORM form, *pointer = NULL;
		if (input[0] == USER_DEF) {
			uint32_t address = m68k_read_memory_32(addrin);
			int16_t words[37];
			_Static_assert(sizeof(form) == sizeof(words), "MFORM word layout");
			if (!word_span(address, sizeof(words)))
				return 1;
			for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
				words[i] = (int16_t)m68k_read_memory_16(address + 2 * i);
			memcpy(&form, words, sizeof(form));
			pointer = &form;
		}
		output[0] = AES(mt_graf_mouse)(input[0], pointer, &client->global);
		goto publish;
	}
	case MENU_REGISTER:
		output[0] = AES(mt_menu_register)(input[0], guest_text(m68k_read_memory_32(addrin), 256),
		                             &client->global);
		goto publish;
	case SHEL_ENVRN: {
		const uint32_t destination = m68k_read_memory_32(addrin);
		const char *prefix = guest_text(m68k_read_memory_32(addrin + 4), 256);
		if (!word_span(destination, 4) || !prefix)
			return 1;
		char *value = NULL;
		output[0] = AES(mt_shel_envrn)(&value, prefix, &client->global);
		m68k_write_memory_32(destination, value && ptos_guest_range((uintptr_t)value, 1)
		                                  ? (uintptr_t)value : 0);
		goto publish;
	}
	case WIND_FIND:
		output[0] = AES(mt_wind_find)(input[0], input[1], &client->global);
		goto publish;
	case GRAF_MKSTATE:
		output[0] = AES(mt_graf_mkstate)(output + 1, output + 2, output + 3, output + 4,
		                            &client->global);
		goto publish;
	case WIND_CALC:
		output[0] = AES(mt_wind_calc)(input[0], input[1], input[2], input[3], input[4],
		                         input[5], output + 1, output + 2, output + 3, output + 4,
		                         &client->global);
		goto publish;
	case RSRC_LOAD:
		output[0] = load_resource(client, m68k_read_memory_32(addrin));
		goto publish;
	case 115: /* rsrc_rcfix */
		output[0] = fix_resource(client, m68k_read_memory_32(addrin), 0);
		goto publish;
	case RSRC_FREE:
		output[0] = release_resource(client);
		goto publish;
	case RSRC_GADDR: {
		uint32_t value = UINT32_MAX;
		output[0] = resource_address(client, input[0], input[1], &value, 0);
		results[0] = output[0] ? value : UINT32_MAX;
		goto publish;
	}
	case RSRC_SADDR: {
		uint32_t slot;
		uint32_t value = m68k_read_memory_32(addrin);
		output[0] = resource_address(client, input[0], input[1], &slot, 1) &&
		            word_span(slot, 4) &&
		            (input[0] == R_OBSPEC || !value || value == UINT32_MAX ||
		             ptos_guest_range(value, 1));
		if (output[0])
			m68k_write_memory_32(slot, value);
		goto publish;
	}
	case APPL_EXIT:
		output[0] = exit_client(client, head);
		goto publish;
	case APPL_GETINFO:
		output[0] = AES(mt_appl_getinfo)(input[0], output + 1, output + 2,
		                           output + 3, output + 4, &client->global);
		goto publish;
	case GRAF_HANDLE:
		output[0] = AES(mt_graf_handle)(output + 1, output + 2,
		                           output + 3, output + 4, &client->global);
		goto publish;
	}
	uint32_t tree = m68k_read_memory_32(addrin);
	const libaes_classic_memory memory = classic_memory(client->owner);
	if (layout) {
		VDI_DISPLAY_METRICS display;
		if (!AES(vdi_display_metrics)(&display)) {
			const libaes_classic_metrics metrics = {
				display.width, display.height, display.cell_width, display.cell_height,
			};
			AES(mt_objc_layout_68k_direct)(tree, opcode, input[0], output, &metrics,
			                   &memory);
		}
	} else if (!AES(mt_objc_tree_68k_direct)(tree, opcode, input, output, &memory)) {
		return 1;
	}
publish:
	AES_TRACE("ParaTos AES image=%08lx opcode=%u result=%d",
	          (unsigned long)image, opcode, output[0]);
	for (unsigned i = 0; i < address_outputs; ++i)
		m68k_write_memory_32(addrout + i * 4, results[i]);
	for (unsigned i = 0; i < outputs; ++i)
		m68k_write_memory_16(intout + i * 2, (uint16_t)output[i]);
	*status = 0;
	return 1;
}

#ifdef PARATOS_ORTHOTOS
long ortho_aes_dispatch(void *pb, BASEPAGE *bp)
{
	if (!ortho_aes_available()) return -1;
	long context = Pinfo(PINFO_AES_CONTEXT_GET, 0, 0);
	if (context < 0) return context;
	classic_client *client = (classic_client *)(uintptr_t)context;
	classic_client *head = client;
	int32_t status = PTOS_ENOSYS;
	dispatch((uintptr_t)pb, &status, client, &head, (uintptr_t)bp, &ortho_stage(bp)->aes);
	if ((uintptr_t)head != (uintptr_t)context)
		Pinfo(PINFO_AES_CONTEXT_SET, head, 0);
	return status;
}
#else
int ptos_aes_classic_dispatch(uint32_t pb, int32_t *status)
{
	int handled = dispatch(pb, status, find_client(), &clients, ptos_process, NULL);
	if (*status)
		AES_TRACE("ParaTos AES image=%08lx pb=%08lx trap status=%ld",
		          (unsigned long)ptos_process, (unsigned long)pb, (long)*status);
	return handled;
}
#endif
