#include <stdlib.h>
#include <string.h>

#include "aes_image.h"
#include "aes_host.h"
#include "host.h"
#include "guest.h"
#include "memory.h"
#include "m68k.h"
#include "tasks.h"
#include "cuisbind.h"
#include "cuis_poll.h"
#include "fpoll_abi.h"
#include "mform.h"
#include "process_identity.h"
#include "../../tos_errors.h"

void *ptos_aes_span(uint64_t address, uint32_t length, int writing)
{
	if (address > UINT32_MAX) return NULL;
	if (!ptos_guest_range(address,length) && !ptos_aes_image_access(address,length,writing))
		return NULL;
	return (void *)(uintptr_t)address;
}

static int read_fields(uint64_t address, void *target, const char *fields)
{
	uint8_t *p = target;
	for (; *fields; fields++) {
		uint32_t n = *fields == 'q' ? 8 : *fields == 'l' ? 4 : *fields == 'w' ? 2 : 1;
		if (!ptos_aes_span(address,n,0)) return 0;
		uint64_t value = n == 8 ? m68k_read_memory_64(address) : n == 4 ? m68k_read_memory_32(address) :
			n == 2 ? m68k_read_memory_16(address) : m68k_read_memory_8(address);
		if (n == 8) memcpy(p,&value,8);
		else if (n == 4) { uint32_t v = value; memcpy(p,&v,4); }
		else if (n == 2) { uint16_t v = value; memcpy(p,&v,2); }
		else *p = value;
		p += n;
		address += n;
	}
	return 1;
}

static int write_fields(uint64_t address, const void *value, const char *fields)
{
	const uint8_t *p = value;
	for (; *fields; fields++) {
		uint32_t n = *fields == 'q' ? 8 : *fields == 'l' ? 4 : *fields == 'w' ? 2 : 1;
		if (!ptos_aes_span(address,n,1)) return 0;
		if (n == 8) { uint64_t v; memcpy(&v,p,8); m68k_write_memory_64(address,v); }
		else if (n == 4) { uint32_t v; memcpy(&v,p,4); m68k_write_memory_32(address,v); }
		else if (n == 2) { uint16_t v; memcpy(&v,p,2); m68k_write_memory_16(address,v); }
		else m68k_write_memory_8(address,*p);
		p += n;
		address += n;
	}
	return 1;
}

static const char *string(uint64_t address)
{
	if (address > UINT32_MAX) return NULL;
	for (uint32_t i = 0; i < PTOS_PATH_MAX; i++) {
		const char *p = ptos_aes_span(address + i,1,0);
		if (!p) break;
		if (!*p) return (const char *)(uintptr_t)address;
	}
	return NULL;
}

static int32_t native_cuis(unsigned op, const uint64_t a[6])
{
	return cuis_native_call(op,a[0],a[1],a[2],a[3],a[4],a[5]);
}

static int32_t cuis_record(unsigned op, const uint64_t a[6], unsigned index,
                           unsigned size, const char *fields)
{
	uint64_t native[6];
	uint8_t record[sizeof(CUIS_ENTRY_STATE)] __attribute__((aligned(8))) = {0};
	if (!ptos_aes_span(a[index],size,1)) return PTOS_EIMBA;
	memcpy(native,a,sizeof(native));
	native[index] = (uintptr_t)record;
	int32_t r = native_cuis(op,native);
	if (r >= 0) write_fields(a[index],record,fields);
	return r;
}

typedef struct aes_endpoint {
	struct aes_endpoint *next;
	uint32_t image;
	int32_t pid, session, wait_fd;
} aes_endpoint;

static aes_endpoint *endpoints;

static aes_endpoint **endpoint_link(uint32_t image)
{
	aes_endpoint **at = &endpoints;
	while (*at && (*at)->image != image) at = &(*at)->next;
	return at;
}

static void remove_endpoint(aes_endpoint **at)
{
	aes_endpoint *endpoint = *at;
	*at = endpoint->next;
	free(endpoint);
}

void ptos_aes_host_drop(uint32_t image)
{
	aes_endpoint **at = endpoint_link(image);
	if (!*at) return;
	aes_endpoint *endpoint = *at;
	if (endpoint->wait_fd >= 0)
		cuis_native_call(CUIS_ENDPOINT_FD,endpoint->session,CUIS_FD_RELEASE,0,0,0,0);
	cuis_native_call(CUIS_SESSION_END,endpoint->session,0,0,0,0,0);
	remove_endpoint(at);
}

static int32_t start_endpoint(uintptr_t metadata)
{
	int32_t pid = ptos_call(GEMDOS_OP_PGETPID,0,0,0,0);
	/* Implicit window operations in CUIS bind to the default endpoint
	 * of the native PROCESS. An in-place overlay can't borrow its parent. */
	for (aes_endpoint *p = endpoints; p; p = p->next)
		if (p->pid == pid) return TOS_EACCDN;
	aes_endpoint *endpoint = malloc(sizeof(*endpoint));
	if (!endpoint) return PTOS_ENSMEM;
	int32_t session = cuis_native_call(CUIS_SESSION_START,0,metadata,0,0,0,0);
	if (session < 0) {
		free(endpoint);
		return session;
	}
	*endpoint = (aes_endpoint){endpoints,ptos_process,pid,session,-1};
	endpoints = endpoint;
	return session;
}

static int32_t guest_cuis(unsigned op, uint64_t a[6])
{
	aes_endpoint **link = endpoint_link(ptos_process);
	aes_endpoint *endpoint = *link;
	if (op != CUIS_SESSION_START && !endpoint) return TOS_EACCDN;
	switch (op) {
	case CUIS_SESSION_START:
	case CUIS_ENDPOINT_PUBLISH: {
		CUIS_ENDPOINT_METADATA metadata;
		if (!read_fields(a[1],&metadata,"lll")) return PTOS_EIMBA;
		const void *label = ptos_aes_span(a[1]+12,sizeof(metadata.label),0);
		if (!label) return PTOS_EIMBA;
		memcpy(metadata.label,label,sizeof(metadata.label));
		if (op == CUIS_SESSION_START) return start_endpoint((uintptr_t)&metadata);
		if (a[0] != (uint32_t)endpoint->session) return TOS_EACCDN;
		return cuis_native_call(op,a[0],(uintptr_t)&metadata,0,0,0,0);
	}
	case CUIS_WINDOW_CREATE: {
		if (!a[4]) return native_cuis(op,a);
		CUIS_WINDOW_FRAME frame;
		if (!ptos_aes_span(a[4],sizeof(frame),1) ||
			!read_fields(a[4],&frame,"wwwwwwwwww")) return PTOS_EIMBA;
		int32_t r = cuis_native_call(op,a[0],a[1],a[2],a[3],(uintptr_t)&frame,0);
		if (r >= 0) write_fields(a[4],&frame,"wwwwwwwwww");
		return r;
	}
	case CUIS_POINTER_STYLE: {
		MFORM shape;
		if (!ptos_aes_span(a[1],sizeof(shape),0)) return PTOS_EIMBA;
		for (unsigned i = 0; i < sizeof(shape)/2; i++)
			((uint16_t *)(void *)&shape)[i] = m68k_read_memory_16(a[1] + i*2);
		return cuis_native_call(op,a[0],(uintptr_t)&shape,a[2],0,0,0);
	}
	case CUIS_DISPLAY_INFO:
		return cuis_record(op,a,0,sizeof(CUIS_DISPLAY_STATE),"llllllll");
	case CUIS_WINDOW_INFO:
		return cuis_record(op,a,1,sizeof(CUIS_WINDOW_STATE),"llll");
	case CUIS_REGION_INFO:
		return cuis_record(op,a,2,sizeof(CUIS_RECT),"llll");
	case CUIS_NOTICE_PEEK:
		return cuis_record(op,a,1,sizeof(CUIS_NOTICE_STATE),"llq");
	case CUIS_PEER_QUERY: {
		CUIS_PEER_STATE state;
		if (!ptos_aes_span(a[3],sizeof(state),1)) return PTOS_EIMBA;
		if (a[2] == CUIS_PEER_BY_LABEL && (!a[4] || a[4] > CUIS_LABEL_MAX ||
			!ptos_aes_span(a[1],a[4],0))) return PTOS_EIMBA;
		int32_t r = cuis_native_call(op,a[0],a[1],a[2],(uintptr_t)&state,a[4],0);
		if (r >= 0) {
			write_fields(a[3],&state,"lllllll");
			memcpy((void *)(uintptr_t)(a[3]+offsetof(CUIS_PEER_STATE,label)),state.label,sizeof(state.label));
		}
		return r;
	}
	case CUIS_ENTRY_INFO: {
		CUIS_ENTRY_STATE state;
		if (!ptos_aes_span(a[3],sizeof(state),1)) return PTOS_EIMBA;
		int32_t r = cuis_native_call(op,a[0],a[1],a[2],(uintptr_t)&state,0,0);
		if (r >= 0) {
			write_fields(a[3],&state,"ll");
			memcpy((void *)(uintptr_t)(a[3]+offsetof(CUIS_ENTRY_STATE,data)),state.data,sizeof(state.data));
		}
		return r;
	}
	case CUIS_ENTRY_PUBLISH:
		if (a[4] > CUIS_ENTRY_BYTES || (a[4] && !ptos_aes_span(a[3],a[4],0))) return PTOS_EIMBA;
		return native_cuis(op,a);
	case CUIS_INPUT_STATE:
	case CUIS_CONTROL_READ: {
		LONG values[4] = {0};
		for (unsigned i = 1; i < 5; i++)
			if (a[i] && !ptos_aes_span(a[i],4,1)) return PTOS_EIMBA;
		int32_t r = cuis_native_call(op,a[0],a[1] ? (uintptr_t)&values[0] : 0,
			a[2] ? (uintptr_t)&values[1] : 0,a[3] ? (uintptr_t)&values[2] : 0,
			a[4] ? (uintptr_t)&values[3] : 0,a[5]);
		if (r >= 0)
			for (unsigned i = 1; i < 5; i++)
				if (a[i]) m68k_write_memory_32(a[i],values[i-1]);
		return r;
	}
	case CUIS_NOTICE_PUBLISH:
	case CUIS_STREAM_WRITE: {
		unsigned index = op == CUIS_NOTICE_PUBLISH ? 4 : 1;
		unsigned count = op == CUIS_NOTICE_PUBLISH ? 5 : 2;
		if (a[count] > CUIS_STREAM_MAX || (a[count] && !ptos_aes_span(a[index],a[count],0)))
			return PTOS_EIMBA;
		/* AES sends 16-byte messages on native queues. Other appl_write
		 * payloads retain their original byte sequence. */
		uint16_t message[8];
		if (a[count] == sizeof(message)) {
			read_fields(a[index],message,"wwwwwwww");
			a[index] = (uintptr_t)message;
		}
		return native_cuis(op,a);
	}
	case CUIS_WINDOW_SURFACE:
		if ((uint32_t)a[1] != CUIS_SURFACE_DETACH) {
			int32_t fd = ptos_aes_surface_fd(a[1]);
			if (fd < 0) return fd;
			a[1] = fd;
		}
		return native_cuis(op,a);
	case CUIS_SESSION_QUERY:
		return a[0] == (uint32_t)endpoint->session ? native_cuis(op,a) : TOS_EACCDN;
	case CUIS_SESSION_END: {
		if (a[0] != (uint32_t)endpoint->session) return TOS_EACCDN;
		int32_t r = native_cuis(op,a);
		if (r >= 0) remove_endpoint(link);
		return r;
	}
	case CUIS_ENDPOINT_FD: {
		if (a[0] != (uint32_t)endpoint->session) return TOS_EACCDN;
		int32_t r = native_cuis(op,a);
		if (r >= 0) endpoint->wait_fd = a[1] == CUIS_FD_RELEASE ? -1 : r;
		return r;
	}
	case CUIS_WINDOW_CONFIGURE:
	case CUIS_WINDOW_DESTROY: case CUIS_WINDOW_SHOW: case CUIS_WINDOW_HIDE:
	case CUIS_WINDOW_RAISE: case CUIS_WINDOW_LOWER: case CUIS_FOCUS_QUERY:
	case CUIS_DISPLAY_LOCK: case CUIS_INPUT_INTERVAL: case CUIS_MOUSE_LOCK:
	case CUIS_KEYBOARD_LOCK: case CUIS_DISPLAY_REDRAW: case CUIS_SURFACE_STATUS:
	case CUIS_SURFACE_BEGIN: case CUIS_SURFACE_END: case CUIS_WINDOW_AT:
	case CUIS_BACKGROUND: case CUIS_WINDOWS_RESET: case CUIS_PEER_RAISE:
	case CUIS_ENDPOINT_BARRIER:
		return native_cuis(op,a);
	default: return PTOS_ENOSYS;
	}
}

static int32_t guest_fcntl(const uint64_t a[6])
{
	int32_t fd = (int16_t)a[0];
	uint64_t address = a[1];
	unsigned code = a[2];
	if (code == 1) {
		fd = ptos_file_handle(fd);
		return fd == PTOS_EIHNDL ? fd : ptos_call(0x104,fd,0,code,0);
	}
	aes_endpoint *endpoint = *endpoint_link(ptos_process);
	if (!endpoint || endpoint->wait_fd < 0 || fd != endpoint->wait_fd) return PTOS_EIHNDL;
	switch (code) {
	case CUIS_FD_CLOCK: {
		ULONG clock;
		if (!ptos_aes_span(address,sizeof(clock),1)) return PTOS_EIMBA;
		int32_t r = ptos_call(0x104,fd,(uintptr_t)&clock,code,0);
		if (r >= 0) m68k_write_memory_32(address,clock);
		return r;
	}
	case CUIS_FD_ARM: {
		CUIS_POLL_REQUEST p;
		const char *fields = "q" "llllllllll" "llllllllll" "llllllllll" "llllllllll" "qll";
		if (!ptos_aes_span(address,sizeof(p),1) || !read_fields(address,&p,fields))
			return PTOS_EIMBA;
		int32_t r = ptos_call(0x104,fd,(uintptr_t)&p,code,0);
		if (r >= 0) write_fields(address,&p,fields);
		return r;
	}
	case CUIS_FD_DISARM: {
		uint64_t registration;
		if (!read_fields(address,&registration,"q")) return PTOS_EIMBA;
		return ptos_call(0x104,fd,(uintptr_t)&registration,code,0);
	}
	case CUIS_FD_COMMIT: {
		CUIS_POLL_COMMIT commit;
		CUIS_POLL_RESULT result;
		if (!read_fields(address,&commit,"qq") ||
			!ptos_aes_span(commit.output,sizeof(result),1)) return PTOS_EIMBA;
		uint64_t output = commit.output;
		commit.output = (uintptr_t)&result;
		int32_t r = ptos_call(0x104,fd,(uintptr_t)&commit,code,0);
		if (r >= 0) write_fields(output,&result,"qllllllll");
		return r;
	}
	case CUIS_FD_STREAM: {
		CUIS_STREAM_REQUEST request;
		CUIS_STREAM_STATE state;
		uint16_t message[8];
		if (!read_fields(address,&request,"qqqllll") ||
			(request.length > CUIS_STREAM_MAX) ||
			(request.length && !ptos_aes_span(request.buffer,request.length,1)) ||
			!ptos_aes_span(request.output,sizeof(state),1)) return PTOS_EIMBA;
		uint64_t output = request.output, buffer = request.buffer;
		request.output = (uintptr_t)&state;
		if (request.length == sizeof(message)) request.buffer = (uintptr_t)message;
		int32_t r = ptos_call(0x104,fd,(uintptr_t)&request,code,0);
		if (r >= 0) {
			write_fields(output,&state,"qllllll");
			if (r == sizeof(message) && request.length == sizeof(message))
				write_fields(buffer,message,"wwwwwwww");
		}
		return r;
	}
	default: return PTOS_ENOSYS;
	}
}

static int32_t guest_poll(const uint64_t a[6])
{
	PTOS_BOUND_POLLFD records[1+CUIS_PROCESS_WAIT_MAX];
	uint32_t count = (uint32_t)a[1] & ~PTOS_POLL_BINDINGS;
	int bound = !!(a[1] & PTOS_POLL_BINDINGS);
	uint32_t stride = bound ? sizeof(PTOS_BOUND_POLLFD) : sizeof(PTOS_POLLFD);
	const char *fields = bound ? "lwwq" : "lww";
	if (count > sizeof(records)/sizeof(records[0]) ||
		(count && !ptos_aes_span(a[0],count*stride,1))) return PTOS_EIMBA;
	for (unsigned i = 0; i < count; i++)
		read_fields(a[0]+i*stride,(uint8_t *)records+i*stride,fields);
	int32_t r = ptos_task_io4(GEMDOS_FPOLL_TIME64,(uintptr_t)records,(uint32_t)a[1],a[2],a[3],NULL);
	if (r >= 0)
		for (unsigned i = 0; i < count; i++)
			write_fields(a[0]+i*stride,(uint8_t *)records+i*stride,fields);
	return r;
}

static int32_t guest_gemdos(unsigned op, const uint64_t a[6])
{
	const char *path;
	void *buffer;
	int32_t fd;
	switch (op) {
	case GEMDOS_OP_DGETDRV: return ptos_call(op,0,0,0,0);
	case GEMDOS_OP_DGETPATH:
		buffer = ptos_aes_span(a[0],128,1);
		return buffer ? ptos_call(op,(uintptr_t)buffer,(int16_t)a[1],0,0) : PTOS_EIMBA;
	case GEMDOS_OP_MALLOC: return ptos_alloc((int32_t)a[0]);
	case GEMDOS_OP_MFREE: return a[0] <= UINT32_MAX ? ptos_free(a[0]) : PTOS_EIMBA;
	case GEMDOS_OP_FOPEN:
	case GEMDOS_OP_FCREATE:
		path = string(a[0]);
		return path ? ptos_file_open(op,path,(uint16_t)a[1]) : PTOS_EIMBA;
	case GEMDOS_OP_FCLOSE: return ptos_file_close((int16_t)a[0]);
	case GEMDOS_OP_FSEEK:
		fd = ptos_file_handle((int16_t)a[1]);
		return fd == PTOS_EIHNDL ? fd : ptos_call(op,(int32_t)a[0],fd,(int16_t)a[2],0);
	case GEMDOS_OP_FREAD:
	case GEMDOS_OP_FWRITE:
		fd = ptos_file_handle((int16_t)a[0]);
		if (fd == PTOS_EIHNDL) return fd;
		if (a[1] > INT32_MAX) return PTOS_EIMBA;
		buffer = ptos_aes_span(a[2],a[1],op == GEMDOS_OP_FREAD);
		return buffer ? ptos_call(op,fd,(uint32_t)a[1],(uintptr_t)buffer,0) : PTOS_EIMBA;
	case GEMDOS_OP_SSYSTEM:
		if ((uint16_t)a[0] == 0xfff8) {
			PROCESS_IDENTITY id;
			if (a[2] != sizeof(id) || !ptos_aes_span(a[1],sizeof(id),1) ||
				!read_fields(a[1],&id,"llll")) return PTOS_EIMBA;
			int32_t r = ptos_call(op,(int16_t)a[0],(uintptr_t)&id,sizeof(id),0);
			if (r >= 0) write_fields(a[1],&id,"llll");
			return r;
		}
		if (a[0] == 11 && a[1] == 0x446)
			return ptos_call(op,11,0x446,0,0);
		return PTOS_ENOSYS;
	case GEMDOS_OP_SYIELD: ptos_task_yield(); return 0;
	case 0x104: return guest_fcntl(a);
	case GEMDOS_FPOLL_TIME64: return guest_poll(a);
	case 0x17d: /* Maccess over the emulated address map. */
		return a[1] <= UINT32_MAX && ptos_aes_span(a[0],a[1],a[2] == 0) ? 0 : PTOS_EIMBA;
	default: return PTOS_ENOSYS;
	}
}

static int32_t guest_launch(const uint64_t a[6])
{
	uint32_t env_size;
	const char *command = ptos_aes_launch_command(ptos_process,&env_size);
	if (!command || a[2] > PTOS_PATH_MAX || strlen(command) >= a[2] ||
		!ptos_aes_span(a[0],20,1) || !ptos_aes_span(a[1],a[2],1)) return PTOS_EIMBA;
	uint32_t env = m68k_read_memory_32(ptos_process + BP_ENV);
	if (!ptos_aes_span(env,env_size,0)) return PTOS_EIMBA;
	memcpy((void *)(uintptr_t)a[1],command,strlen(command)+1);
	uint32_t result[] = {a[1], ptos_process + BP_TAIL, env, env_size, 0};
	write_fields(a[0],result,"lllll");
	return 0;
}

void ptos_aes_host_trap(void)
{
	uint32_t service = m68k_get_reg(NULL,M68K_REG_D1);
	uint32_t block = m68k_get_reg(NULL,M68K_REG_D2);
	uint64_t args[7];
	int32_t r = PTOS_EIMBA;
	if (read_fields(block,args,"qqqqqqq") && args[0] <= UINT32_MAX) {
		unsigned op = args[0];
		uint64_t *a = args + 1;
		switch (service) {
		case AES_HOST_CUIS: r = guest_cuis(op,a); break;
		case AES_HOST_GEMDOS: r = guest_gemdos(op,a); break;
		case AES_HOST_DRVMAP: r = ptos_bios_call(10,0,0); break;
		case AES_HOST_LAUNCH: r = guest_launch(a); break;
		default: r = ptos_aes_vdi_call(service,op,a); break;
		}
	}
	m68k_set_reg(M68K_REG_D0,r);
}
