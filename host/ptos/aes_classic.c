#include <stddef.h>
#include <stdint.h>
#ifdef PARATOS_NATIVE_AES
#include <stdlib.h>
#include <string.h>
#endif

#include "aes_classic.h"
#include "aesopcodes.h"
#include "guest.h"
#include "host.h"
#include "libaes_classic.h"
#include "libvdi_display.h"
#include "memory.h"
#ifdef PARATOS_NATIVE_AES
#include "aes_image.h"
#include "libaes.h"
#include "tasks.h"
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

static void *write_span(void *context, uint32_t address, uint32_t length)
{
	(void)context;
	if (!ptos_guest_range(address, length))
		return NULL;
	return (void *)(uintptr_t)address;
}

static const void *read_span(void *context, uint32_t address, uint32_t length)
{
	return write_span(context, address, length);
}

static int word_span(uint32_t address, uint32_t length)
{
	return !(address & 1) && ptos_guest_range(address, length);
}

#ifdef PARATOS_NATIVE_AES
enum { RSC_HEADER_BYTES = 36, RSC_TREE_OFFSET = 18, RSC_LENGTH_OFFSET = 34,
       RSC_EXTENDED = 4 };

typedef struct classic_resource {
	struct classic_resource *next;
	uint64_t allocation_id;
	uint32_t image, trees;
	uint16_t length;
	uint8_t owned;
	uint8_t header[RSC_HEADER_BYTES];
} classic_resource;

typedef struct classic_client {
	struct classic_client *next;
	uint32_t image, guest_global;
	AESGLOBAL global;
	int16_t workstation;
	int waiting;
	classic_resource *resources;
} classic_client;

static classic_client *clients;

static void free_resources(classic_client *client, int release_guest)
{
	while (client->resources) {
		classic_resource *resource = client->resources;
		client->resources = resource->next;
		if (release_guest && resource->owned &&
		    ptos_allocation_id(resource->image, resource->length) == resource->allocation_id)
			ptos_free(resource->image);
		free(resource);
	}
}

void ptos_aes_classic_drop(uint32_t image)
{
	classic_client **link = &clients;
	while (*link) {
		classic_client *client = *link;
		if (client->image == image)
			client->image = 0;
		if (client->image || client->waiting || !mt_appl_exit(&client->global)) {
			link = &client->next;
			continue;
		}
		*link = client->next;
		free_resources(client, 0);
		free(client);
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
	return client ? client->workstation : 0;
}

typedef struct {
	AESGLOBAL *global;
	const int16_t *input;
	int16_t *output;
	int16_t message[8];
	char alert[256];
} classic_wait;

static void wait_multi(void *argument)
{
	classic_wait *call = argument;
	const int16_t *in = call->input;
	int16_t *out = call->output;
	const uint32_t interval = (uint16_t)in[14] | ((uint32_t)(uint16_t)in[15] << 16);
	out[0] = mt_evnt_multi(in[0], in[1], in[2], in[3], in[4], in[5], in[6], in[7],
	                       in[8], in[9], in[10], in[11], in[12], in[13], call->message,
	                       interval, out + 1, out + 2, out + 3, out + 4, out + 5,
	                       out + 6, call->global);
}

static void wait_timer(void *argument)
{
	classic_wait *call = argument;
	const uint32_t interval = (uint16_t)call->input[0] |
	                         ((uint32_t)(uint16_t)call->input[1] << 16);
	call->output[0] = mt_evnt_timer(interval, call->global);
}

static void wait_alert(void *argument)
{
	classic_wait *call = argument;
	call->output[0] = mt_form_alert(call->input[0], call->alert, call->global);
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

static int16_t init_client(uint32_t global, classic_client *client)
{
	if (client) {
		if (client->guest_global != global || client->waiting)
			return -1;
		publish_global(client, global);
		return client->global.ap_id;
	}
	ptos_aes_classic_drop(0);
	if (!ptos_guest_range(ptos_process, BP_TAIL + 128))
		return -1;
	uint32_t length, accessory;
	const char *command = ptos_aes_launch_command(ptos_process, &length, &accessory);
	uint32_t env = m68k_read_memory_32(ptos_process + BP_ENV);
	if (!command || !ptos_guest_range(env, length))
		return -1;

	client = calloc(1, sizeof(*client));
	if (!client)
		return -1;
	const AES_PRG_LAUNCH launch = {
		command, (const char *)(uintptr_t)(ptos_process + BP_TAIL),
		(const char *)(uintptr_t)env, length, accessory,
	};
	const int16_t id = mt_appl_init_68k(&client->global, &launch);
	if (id <= 0) {
		free(client);
		return id;
	}
	client->image = ptos_process;
	client->guest_global = global;
	client->next = clients;
	clients = client;
	publish_global(client, global);
	return id;
}

static int16_t exit_client(classic_client *client)
{
	if (!mt_appl_exit(&client->global))
		return 0;
	classic_client **link = &clients;
	while (*link != client)
		link = &(*link)->next;
	*link = client->next;
	free_resources(client, 1);
	publish_global(NULL, client->guest_global);
	free(client);
	return 1;
}
static void publish_resource(classic_client *client, const classic_resource *resource)
{
	uint32_t global = client->guest_global;
	m68k_write_memory_32(global + 10, resource ? resource->trees : 0);
	m68k_write_memory_32(global + 14, resource ? resource->image : 0);
	m68k_write_memory_16(global + 18, resource ? resource->length : 0);
}

static int fix_resource(classic_client *client, uint32_t image, uint16_t file_bytes)
{
	if (!word_span(image, RSC_HEADER_BYTES))
		return 0;
	uint32_t length = m68k_read_memory_16(image + RSC_LENGTH_OFFSET);
	if (length < RSC_HEADER_BYTES)
		return 0;
	if (m68k_read_memory_16(image) & RSC_EXTENDED) {
		if ((length & 1) || !ptos_allocation_id(image, length + 4))
			return 0;
		const uint32_t extended = m68k_read_memory_32(image + length);
		if (extended < length + 12 || extended > UINT16_MAX)
			return 0;
		length = extended;
	}
	if (file_bytes && length != file_bytes)
		return 0;
	const uint64_t allocation = ptos_allocation_id(image, length);
	if (!allocation)
		return 0;

	for (const classic_resource *r = client->resources; r; r = r->next)
		if (r->image == image && r->allocation_id == allocation)
			return 0;

	VDI_DISPLAY_METRICS display;
	if (vdi_display_metrics(&display))
		return 0;
	const libaes_classic_metrics metrics = {
		display.width, display.height, display.cell_width, display.cell_height,
	};
	const void *original = (const void *)(uintptr_t)image;
	uint8_t *scratch = malloc((size_t)length * 2);
	classic_resource *resource = calloc(1, sizeof(*resource));
	int ok = scratch && resource &&
	         mt_rsrc_fix_68k(original, scratch, scratch + length, length, image, &metrics);
	if (ok) {
		resource->allocation_id = allocation;
		resource->image = image;
		resource->length = length;
		resource->trees = image + m68k_read_memory_16(image + RSC_TREE_OFFSET);
		resource->owned = file_bytes != 0;
		memcpy(resource->header, original, sizeof(resource->header));
		memcpy((void *)(uintptr_t)image, scratch, length);
		resource->next = client->resources;
		client->resources = resource;
		publish_resource(client, resource);
	} else {
		free(resource);
	}
	free(scratch);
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
	if (!mt_shel_find(path, &client->global))
		return 0;
	int32_t fd = ptos_call(GEMDOS_OP_FOPEN, (intptr_t)path, 0, 0, 0);
	if (fd < 0)
		return 0;
	int32_t length = ptos_call(GEMDOS_OP_FSEEK, 0, fd, 2, 0);
	int32_t image = 0;
	uint32_t used = 0;
	if (length >= RSC_HEADER_BYTES && length <= UINT16_MAX &&
	    ptos_call(GEMDOS_OP_FSEEK, 0, fd, 0, 0) == 0) {
		image = ptos_alloc(length);
		if (image > 0) {
			while (used < (uint32_t)length) {
				const uint32_t left = (uint32_t)length - used;
				int32_t n = ptos_call(GEMDOS_OP_FREAD, fd, left, (uint32_t)image + used, 0);
				if (n <= 0 || (uint32_t)n > left)
					break;
				used += n;
			}
		}
	}
	const int32_t closed = ptos_call(GEMDOS_OP_FCLOSE, fd, 0, 0, 0);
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
			free(r);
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
	free(r);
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
	return mt_rsrc_addr_68k(image, r->length, r->image, type, index, value, slot_only);
}
#endif

int ptos_aes_classic_tree(uint32_t pb, int32_t *status)
{
	if (!word_span(pb, AESPB_BYTES))
		return 0;
	uint32_t control = m68k_read_memory_32(pb + AESPB_CONTROL);
	if (!word_span(control, 10))
		return 0;
	uint16_t opcode = m68k_read_memory_16(control);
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
#ifdef PARATOS_NATIVE_AES
	case EVNT_TIMER:
		input_count = 2; address_count = 0; break;
	case EVNT_MULTI:
		input_count = 16; output_count = 7; break;
	case FORM_ALERT:
		input_count = 1; break;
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
		input_count = 0; address_count = 0; break;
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
	case APPL_EXIT:
		input_count = 0; address_count = 0; break;
	case APPL_GETINFO:
		input_count = 1; output_count = 5; address_count = 0; break;
	case GRAF_HANDLE:
		input_count = 0; output_count = 5; address_count = 0; break;
#endif
	default: return 0;
	}

	*status = PTOS_EIMBA;
	uint32_t global = m68k_read_memory_32(pb + AESPB_GLOBAL);
	uint32_t intin = m68k_read_memory_32(pb + AESPB_INTIN);
	uint32_t intout = m68k_read_memory_32(pb + AESPB_INTOUT);
	uint32_t addrin = m68k_read_memory_32(pb + AESPB_ADDRIN);
	uint32_t addrout = m68k_read_memory_32(pb + AESPB_ADDROUT);
	unsigned inputs = m68k_read_memory_16(control + 2);
	unsigned outputs = m68k_read_memory_16(control + 4);
	unsigned addresses = m68k_read_memory_16(control + 6);
	if (inputs < input_count || inputs > 16 || outputs < output_count || outputs > 7 ||
	    addresses < address_count || addresses > 3 || m68k_read_memory_16(control + 8) > address_outputs) {
		*status = PTOS_ENOSYS;
		return 1;
	}
	if (!word_span(global, AESGLOBAL_BYTES) || (inputs ? !word_span(intin, inputs * 2) : (intin & 1)) ||
	    !word_span(intout, outputs * 2) || (addresses ? !word_span(addrin, addresses * 4) : (addrin & 1)) ||
	    (address_outputs ? !word_span(addrout, 4) : (addrout & 1)))
		return 1;

	int16_t input[16] = {0};
	int16_t output[7] = {0};
	for (unsigned i = 0; i < input_count; ++i)
		input[i] = (int16_t)m68k_read_memory_16(intin + i * 2);
	if ((opcode == MENU_IENABLE && ((uint16_t)input[0] & 0x8000)) ||
	    (opcode == OBJC_CHANGE && input[7]))
		return 0;
#ifdef PARATOS_NATIVE_AES
	classic_client *client = find_client();
	if (opcode == APPL_INIT) {
		output[0] = init_client(global, client);
		goto publish;
	}
	if (!client || client->guest_global != global || client->waiting) {
		*status = PTOS_ENOSYS;
		return 1;
	}
	switch (opcode) {
	case EVNT_TIMER: {
		classic_wait call = {.global = &client->global, .input = input, .output = output};
		client->waiting = 1;
		ptos_task_aes_wait(wait_timer, &call);
		client->waiting = 0;
		if (!client->image) {
			ptos_aes_classic_drop(0);
			return 1;
		}
		goto publish;
	}
	case EVNT_MULTI: {
		const uint32_t message = m68k_read_memory_32(addrin);
		if ((input[0] & MU_MESAG) && !word_span(message, 16))
			return 1;
		classic_wait call = {.global = &client->global, .input = input, .output = output};
		client->waiting = 1;
		ptos_task_aes_wait(wait_multi, &call);
		client->waiting = 0;
		if (!client->image) {
			ptos_aes_classic_drop(0);
			return 1;
		}
		if ((output[0] & MU_MESAG) && word_span(message, 16))
			for (unsigned i = 0; i < 8; ++i)
				m68k_write_memory_16(message + 2 * i, call.message[i]);
		goto publish;
	}
	case FORM_ALERT: {
		const char *alert = guest_text(m68k_read_memory_32(addrin), 256);
		if (!alert)
			return 1;
		classic_wait call = {.global = &client->global, .input = input, .output = output};
		strcpy(call.alert, alert);
		client->waiting = 1;
		ptos_task_aes_wait(wait_alert, &call);
		client->waiting = 0;
		if (!client->image) {
			ptos_aes_classic_drop(0);
			return 1;
		}
		goto publish;
	}
	case APPL_FIND: {
		const uint32_t name = m68k_read_memory_32(addrin);
		const char *value = !name || (name >> 16) >= 0xfffe
		                   ? (const char *)(uintptr_t)name : guest_text(name, 256);
		output[0] = !value && name ? -1 : mt_appl_find(value, &client->global);
		goto publish;
	}
	case 18: { /* appl_search */
		const uint32_t name = m68k_read_memory_32(addrin);
		if (!ptos_guest_range(name, 9))
			return 1;
		output[0] = mt_appl_search(input[0], (char *)(uintptr_t)name,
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
		output[0] = mt_graf_mouse(input[0], pointer, &client->global);
		goto publish;
	}
	case MENU_REGISTER:
		output[0] = mt_menu_register(input[0], guest_text(m68k_read_memory_32(addrin), 256),
		                             &client->global);
		goto publish;
	case SHEL_ENVRN: {
		const uint32_t destination = m68k_read_memory_32(addrin);
		const char *prefix = guest_text(m68k_read_memory_32(addrin + 4), 256);
		if (!word_span(destination, 4) || !prefix)
			return 1;
		char *value = NULL;
		output[0] = mt_shel_envrn(&value, prefix, &client->global);
		m68k_write_memory_32(destination, value && ptos_guest_range((uintptr_t)value, 1)
		                                  ? (uintptr_t)value : 0);
		goto publish;
	}
	case WIND_CREATE:
		output[0] = mt_wind_create(input[0], input[1], input[2], input[3],
		                           input[4], &client->global);
		goto publish;
	case WIND_OPEN:
		output[0] = mt_wind_open(input[0], input[1], input[2], input[3],
		                         input[4], &client->global);
		goto publish;
	case WIND_CLOSE:
		output[0] = mt_wind_close(input[0], &client->global);
		goto publish;
	case WIND_DELETE:
		output[0] = mt_wind_delete(input[0], &client->global);
		goto publish;
	case WIND_FIND:
		output[0] = mt_wind_find(input[0], input[1], &client->global);
		goto publish;
	case WIND_SET:
		if (input[1] == WF_NAME || input[1] == WF_INFO) {
			const uint32_t address = ((uint32_t)(uint16_t)input[2] << 16) | (uint16_t)input[3];
			const char *text = guest_text(address, 256);
			if (!text)
				return 1;
			output[0] = mt_wind_set_str(input[0], input[1], text, &client->global);
		} else if (input[1] != WF_NEWDESK && input[1] != WF_SCREEN) {
			output[0] = mt_wind_set(input[0], input[1], input[2], input[3],
			                        input[4], input[5], &client->global);
		}
		goto publish;
	case WIND_NEW:
		output[0] = mt_wind_new(&client->global);
		goto publish;
	case GRAF_MKSTATE:
		output[0] = mt_graf_mkstate(output + 1, output + 2, output + 3, output + 4,
		                            &client->global);
		goto publish;
	case WIND_GET:
		if (input[1] == WF_COLOR || input[1] == WF_DCOLOR) {
			if (inputs < 3)
				return 1;
			output[1] = (int16_t)m68k_read_memory_16(intin + 4);
		}
		if (input[1] != WF_SCREEN && input[1] != WF_NEWDESK)
			output[0] = mt_wind_get(input[0], input[1], output + 1, output + 2,
			                        output + 3, output + 4, &client->global);
		goto publish;
	case WIND_CALC:
		output[0] = mt_wind_calc(input[0], input[1], input[2], input[3], input[4],
		                         input[5], output + 1, output + 2, output + 3, output + 4,
		                         &client->global);
		goto publish;
	case OBJC_DRAW: {
		const GRECT clip = {input[2], input[3], input[4], input[5]};
		output[0] = mt_objc_draw_68k(m68k_read_memory_32(addrin), input[0], input[1],
		                            &clip, &client->global, read_span, NULL);
		goto publish;
	}
	case FORM_DIAL:
		output[0] = mt_form_dial(input[0], input[1], input[2], input[3], input[4],
		                         input[5], input[6], input[7], input[8], &client->global);
		goto publish;
	case WIND_UPDATE:
		output[0] = mt_wind_update(input[0], &client->global);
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
		m68k_write_memory_32(addrout, output[0] ? value : UINT32_MAX);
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
		output[0] = exit_client(client);
		goto publish;
	case APPL_GETINFO:
		output[0] = mt_appl_getinfo(input[0], output + 1, output + 2,
		                           output + 3, output + 4, &client->global);
		goto publish;
	case GRAF_HANDLE:
		output[0] = mt_graf_handle(output + 1, output + 2,
		                           output + 3, output + 4, &client->global);
		client->workstation = output[0];
		goto publish;
	}
#endif
	uint32_t tree = m68k_read_memory_32(addrin);
	if (layout) {
		VDI_DISPLAY_METRICS display;
		if (!vdi_display_metrics(&display)) {
			const libaes_classic_metrics metrics = {
				display.width, display.height, display.cell_width, display.cell_height,
			};
			mt_objc_layout_68k(tree, opcode, input[0], output, &metrics,
			                   read_span, write_span, NULL);
		}
	} else if (!mt_objc_tree_68k(tree, opcode, input, output, read_span, write_span, NULL)) {
		return 1;
	}
#ifdef PARATOS_NATIVE_AES
publish:
#endif
	for (unsigned i = 0; i < outputs; ++i)
		m68k_write_memory_16(intout + i * 2, (uint16_t)output[i]);
	*status = 0;
	return 1;
}
