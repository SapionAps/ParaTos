#include <stdlib.h>
#include <string.h>

#include "aes_image.h"
#include "aes_host.h"
#if __has_include("native_fd_abi.h")
#include "native_fd_abi.h"
#endif
#include "host.h"
#include "guest.h"
#include "memory.h"
#include "m68k.h"
#include "tasks.h"
#include "cuisbind.h"
#include "cuis_poll.h"
#include "cuis_process_receipt.h"
#include "directory.h"
#include "fpoll_abi.h"
#include "mform.h"
#include "process_identity.h"
#include "pexecve.h"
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

static const char *bounded_string(uint64_t address, uint32_t limit)
{
	if (address > UINT32_MAX) return NULL;
	for (uint32_t i = 0; i < limit; i++) {
		const char *p = ptos_aes_span(address + i,1,0);
		if (!p) break;
		if (!*p) return (const char *)(uintptr_t)address;
	}
	return NULL;
}

static const char *path_at(uint64_t address)
{
	return bounded_string(address,PTOS_PATH_MAX);
}

static int32_t native_cuis(unsigned op, const uint64_t a[6])
{
	if (((op == CUIS_DISPLAY_LOCK || op == CUIS_MOUSE_LOCK) && a[2]) ||
		(op == CUIS_STREAM_WRITE && a[3]))
		return ptos_task_cuis(op,a);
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
	int32_t pid, session, wait_fd, receipt_fd;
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

int ptos_aes_host_private_fd(int32_t fd)
{
	for (aes_endpoint *p = endpoints; p; p = p->next)
		if ((p->wait_fd == fd || p->receipt_fd == fd) &&
			p->pid == ptos_call(GEMDOS_OP_PGETPID,0,0,0,0)) return 1;
	return ptos_aes_vdi_private_fd(fd);
}

void ptos_aes_host_drop(uint32_t image)
{
	aes_endpoint **at = endpoint_link(image);
	if (!*at) return;
	aes_endpoint *endpoint = *at;
	if (endpoint->pid == ptos_call(GEMDOS_OP_PGETPID,0,0,0,0)) {
		if (endpoint->wait_fd >= 0)
			cuis_native_call(CUIS_ENDPOINT_FD,endpoint->session,CUIS_FD_RELEASE,0,0,0,0);
		cuis_native_call(CUIS_SESSION_END,endpoint->session,0,0,0,0,0);
	}
	remove_endpoint(at);
}

static int32_t start_endpoint(uintptr_t metadata)
{
	int32_t pid = ptos_call(GEMDOS_OP_PGETPID,0,0,0,0);
	if (pid <= 0) return TOS_EACCDN;
	/* Implicit window operations in CUIS bind to the default endpoint
	 * of the native PROCESS. An in-place overlay can't borrow its parent. */
	for (aes_endpoint *p = endpoints; p; p = p->next)
		if (p->pid == pid) return TOS_EACCDN;
	aes_endpoint *endpoint = malloc(sizeof(*endpoint));
	if (!endpoint) return PTOS_ENSMEM;
	int32_t session = cuis_native_call(CUIS_SESSION_START,CUIS_SESSION_BE_WORDS,metadata,0,0,0,0);
	if (session < 0) {
		free(endpoint);
		return session;
	}
	*endpoint = (aes_endpoint){endpoints,ptos_process,pid,session,-1,-1};
	endpoints = endpoint;
	return session;
}

static int32_t guest_receipt(aes_endpoint *endpoint, const uint64_t a[6])
{
	if (a[0] != (uint32_t)endpoint->session) return TOS_EACCDN;
	unsigned op = a[1];
	if (op == CUIS_RECEIPT_RESERVE_FD) {
		if (endpoint->receipt_fd >= 0) return TOS_EACCDN;
		int32_t r = native_cuis(CUIS_STREAM_RECEIPT,a);
		if (r >= 0) endpoint->receipt_fd = r;
		return r;
	}
	if (op == CUIS_RECEIPT_FINISH_LAUNCH) {
		if (endpoint->receipt_fd < 0 || a[2] != (uint32_t)endpoint->receipt_fd)
			return PTOS_EIHNDL;
		int32_t r = native_cuis(CUIS_STREAM_RECEIPT,a);
		endpoint->receipt_fd = -1;
		return r;
	}
	CUIS_PROCESS_RECEIPT receipt;
	const char *fields = "lllllllllwwll";
	if (a[3] != sizeof(receipt)) return PTOS_EINVAL;
	if (op == CUIS_RECEIPT_NEXT_COMPLETION) {
		if (!ptos_aes_span(a[2],sizeof(receipt),1)) return PTOS_EIMBA;
		int32_t r = cuis_native_call(CUIS_STREAM_RECEIPT,a[0],op,(uintptr_t)&receipt,a[3],a[4],a[5]);
		if (r == 1) write_fields(a[2],&receipt,fields);
		return r;
	}
	if (op == CUIS_RECEIPT_PUBLISH_COMPLETION) {
		uint16_t message[8];
		if (a[5] != (CUIS_STREAM_WORDS | sizeof(message)) || !read_fields(a[2],&receipt,fields) ||
			!read_fields(a[4],message,"wwwwwwww")) return PTOS_EIMBA;
		return cuis_native_call(CUIS_STREAM_RECEIPT,a[0],op,(uintptr_t)&receipt,a[3],
		                         (uintptr_t)message,a[5]);
	}
	return PTOS_ENOSYS;
}

static int32_t guest_batch(aes_endpoint *endpoint, const uint64_t a[6])
{
	if (a[0] != (uint32_t)endpoint->session) return TOS_EACCDN;
	unsigned op = a[1] >> 32;
	if (op == CUIS_BATCH_QUERY) {
		CUIS_BATCH_STATUS status;
		if (!ptos_aes_span(a[2],sizeof(status),1)) return PTOS_EIMBA;
		int32_t r = cuis_native_call(CUIS_STREAM_BATCH,a[0],a[1],(uintptr_t)&status,a[3],a[4],a[5]);
		if (r >= 0) write_fields(a[2],&status,"llllllll");
		return r;
	}
	if (op == CUIS_BATCH_SEAL) return native_cuis(CUIS_STREAM_BATCH,a);
	unsigned pointer = op == CUIS_BATCH_STAGE ? 3 : 2;
	unsigned count = pointer + 1;
	uint16_t message[CUIS_BATCH_BYTES / sizeof(uint16_t)];
	uint64_t native[6];
	memcpy(native,a,sizeof(native));
	/* Batches used by libaes are arrays of conventional 8-word messages. */
	if (a[count] > sizeof(message) || a[count] % 16) return PTOS_EINVAL;
	if (a[count]) {
		if (!ptos_aes_span(a[pointer],a[count],op == CUIS_BATCH_READ)) return PTOS_EIMBA;
		if (op != CUIS_BATCH_READ)
			for (unsigned i = 0; i < a[count] / 2; i++)
				message[i] = m68k_read_memory_16(a[pointer]+2*i);
		native[pointer] = (uintptr_t)message;
	} else if (a[pointer]) return PTOS_EINVAL;
	int32_t r = native_cuis(CUIS_STREAM_BATCH,native);
	if (op == CUIS_BATCH_READ && r > 0 && (uint32_t)r <= a[count])
		for (unsigned i = 0; i < (unsigned)r / 2; i++)
			m68k_write_memory_16(a[pointer]+2*i,message[i]);
	return r;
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
	case CUIS_STREAM_RECEIPT: return guest_receipt(endpoint,a);
	case CUIS_STREAM_BATCH: return guest_batch(endpoint,a);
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
		uint64_t bytes = a[count] & ~(uint64_t)CUIS_STREAM_WORDS;
		if (bytes > CUIS_STREAM_MAX || (bytes && !ptos_aes_span(a[index],bytes,0)))
			return PTOS_EIMBA;
		uint16_t message[8];
		if (a[count] & CUIS_STREAM_WORDS) {
			if (bytes != sizeof(message)) return PTOS_EINVAL;
			if (!read_fields(a[index],message,"wwwwwwww")) return PTOS_EIMBA;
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
#ifdef CUIS_WINDOW_MOVE_PREVIEW
	case CUIS_WINDOW_MOVE_PREVIEW:
#endif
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

static int32_t endpoint_control(int32_t fd, void *data, unsigned code)
{
	int32_t result = PTOS_ENOSYS;
#ifdef GEMDOS_FCNTL32
	result = ptos_call(GEMDOS_FCNTL32,fd,(uintptr_t)data,code,0);
#endif
	if (result == PTOS_ENOSYS && fd <= INT16_MAX)
		result = ptos_call(GEMDOS_OP_FCNTL,fd,(uintptr_t)data,code,0);
	return result;
}

static int32_t guest_fcntl(const uint64_t a[6])
{
	if (a[0] > INT32_MAX) return PTOS_EIHNDL;
	int32_t fd = (int32_t)a[0];
	uint64_t address = a[1];
	unsigned code = a[2];
	if (code >= 1 && code <= 4)
		return fd <= INT16_MAX ? ptos_file_control(fd, address, code) : PTOS_EIHNDL;
	aes_endpoint *endpoint = *endpoint_link(ptos_process);
	if (!endpoint || endpoint->wait_fd < 0 || fd != endpoint->wait_fd) return PTOS_EIHNDL;
	switch (code) {
	case CUIS_FD_CLOCK: {
		ULONG clock;
		if (!ptos_aes_span(address,sizeof(clock),1)) return PTOS_EIMBA;
		int32_t r = endpoint_control(fd,&clock,code);
		if (r >= 0) m68k_write_memory_32(address,clock);
		return r;
	}
	case CUIS_FD_ARM: {
		CUIS_POLL_REQUEST p;
		const char *fields = "q" "llllllllll" "llllllllll" "llllllllll" "llllllllll" "qll";
		if (!ptos_aes_span(address,sizeof(p),1) || !read_fields(address,&p,fields))
			return PTOS_EIMBA;
		int32_t r = endpoint_control(fd,&p,code);
		if (r >= 0) write_fields(address,&p,fields);
		return r;
	}
	case CUIS_FD_DISARM: {
		uint64_t registration;
		if (!read_fields(address,&registration,"q")) return PTOS_EIMBA;
		return endpoint_control(fd,&registration,code);
	}
	case CUIS_FD_COMMIT: {
		CUIS_POLL_COMMIT commit;
		CUIS_POLL_RESULT result;
		if (!read_fields(address,&commit,"qq") ||
			!ptos_aes_span(commit.output,sizeof(result),1)) return PTOS_EIMBA;
		uint64_t output = commit.output;
		commit.output = (uintptr_t)&result;
		int32_t r = endpoint_control(fd,&commit,code);
		if (r >= 0) write_fields(output,&result,"qllllllll");
		return r;
	}
	case CUIS_FD_STREAM: {
		CUIS_STREAM_REQUEST request;
		CUIS_STREAM_STATE state;
		if (!read_fields(address,&request,"qqqllll") ||
			(request.length > CUIS_STREAM_MAX) ||
			(request.length && !ptos_aes_span(request.buffer,request.length,1)) ||
			!ptos_aes_span(request.output,sizeof(state),1)) return PTOS_EIMBA;
		uint64_t output = request.output;
		request.output = (uintptr_t)&state;
		int32_t r = endpoint_control(fd,&request,code);
		if (r >= 0) write_fields(output,&state,"qllllll");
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

static int32_t guest_vector(uint32_t address, const char ***output, uint32_t *remaining)
{
	if (!address) return 0;
	const char **vector = calloc(PEXECVE_MAX_ENTRIES + 1,sizeof(*vector));
	if (!vector) return PTOS_ENSMEM;
	int32_t result = PTOS_ERANGE;
	for (unsigned i = 0; i <= PEXECVE_MAX_ENTRIES; i++) {
		uint64_t slot = (uint64_t)address + 4*i;
		if (!ptos_aes_span(slot,4,0)) {
			result = PTOS_EIMBA;
			break;
		}
		uint32_t value = m68k_read_memory_32(slot);
		if (!value) {
			*output = vector;
			return 0;
		}
		if (i == PEXECVE_MAX_ENTRIES) break;
		vector[i] = bounded_string(value,*remaining);
		if (!vector[i]) {
			result = PTOS_EIMBA;
			break;
		}
		*remaining -= strlen(vector[i]) + 1;
	}
	free(vector);
	return result;
}

static int32_t guest_exec(const uint64_t a[6])
{
	PEXECVE_LAUNCH launch;
	if (a[0] != PEXECVE_START_ATTRS && a[0] != PEXECVE_DEFER_ATTRS) return PTOS_ENOSYS;
	if (a[2] != sizeof(launch) || a[3] || !read_fields(a[1],&launch,"llllllll"))
		return PTOS_EIMBA;
	aes_endpoint *endpoint = *endpoint_link(ptos_process);
	if (launch.process_fd != -1 &&
		(!endpoint || endpoint->receipt_fd < 0 || endpoint->receipt_fd != launch.process_fd))
		return PTOS_EIHNDL;
	if (!path_at(launch.path) || (launch.directory && !path_at(launch.directory)) ||
		(launch.classic_tail && !ptos_aes_span(launch.classic_tail,128,0))) return PTOS_EIMBA;
	const char **argv = NULL, **envp = NULL;
	uint32_t remaining = PEXECVE_ARG_MAX;
	int32_t result = guest_vector(launch.argv,&argv,&remaining);
	if (result >= 0) result = guest_vector(launch.envp,&envp,&remaining);
	if (result >= 0) {
		launch.argv = (uintptr_t)argv;
		launch.envp = (uintptr_t)envp;
		result = ptos_call(GEMDOS_PEXECVE,a[0],(uintptr_t)&launch,sizeof(launch),0);
	}
	free(argv);
	free(envp);
	return result;
}

/* Classic callers can supply a WORD bit pattern. Native callers can
 * supply a signed LONG or its zero-extended 32-bit representation. */
static int32_t guest_file_argument(uint64_t value, int native)
{
	if (!native && value <= UINT16_MAX) return (int16_t)value;
	if (value <= UINT32_MAX || value >= (uint64_t)INT32_MIN) return (int32_t)value;
	return PTOS_EIHNDL;
}

static int32_t guest_gemdos(unsigned op, const uint64_t a[6])
{
	const unsigned requested = op;
	const char *path;
	void *buffer;
	int32_t fd;
	/* Files opened by the guest AES share the guest's bounded namespace. */
#ifdef GEMDOS_FOPEN32
	switch (op) {
	case GEMDOS_FOPEN32: op = GEMDOS_OP_FOPEN; break;
	case GEMDOS_FCREATE32: op = GEMDOS_OP_FCREATE; break;
	case GEMDOS_FCLOSE32: op = GEMDOS_OP_FCLOSE; break;
	case GEMDOS_FREAD32: op = GEMDOS_OP_FREAD; break;
	case GEMDOS_FWRITE32: op = GEMDOS_OP_FWRITE; break;
	case GEMDOS_FSEEK32: op = GEMDOS_OP_FSEEK; break;
	case GEMDOS_FSYNC32: op = GEMDOS_OP_FSYNC; break;
	}
#endif
	const int native_descriptor = requested != op;
	switch (op) {
	case GEMDOS_DCNTL: {
		GEMDOS_FS_INFORMATION info;
		if (a[0] != GEMDOS_FS_INFO) return PTOS_ENOSYS;
		path = path_at(a[1]);
		buffer = ptos_aes_span(a[2],sizeof(info),1);
		if (!path || !buffer) return PTOS_EIMBA;
		int32_t r = ptos_call(op,GEMDOS_FS_INFO,(uintptr_t)path,(uintptr_t)&info,0);
		if (!r) {
			memcpy(buffer,info.name,sizeof(info.name));
			write_fields(a[2]+offsetof(GEMDOS_FS_INFORMATION,version),&info.version,"ll");
			memcpy((uint8_t *)buffer+offsetof(GEMDOS_FS_INFORMATION,type_name),
			       info.type_name,sizeof(info.type_name));
		}
		return r;
	}
	case GEMDOS_OP_DGETDRV: return ptos_call(op,0,0,0,0);
	case GEMDOS_OP_DGETPATH:
		buffer = ptos_aes_span(a[0],128,1);
		return buffer ? ptos_call(op,(uintptr_t)buffer,(int16_t)a[1],0,0) : PTOS_EIMBA;
	case GEMDOS_OP_MALLOC: return ptos_alloc((int32_t)a[0]);
	case GEMDOS_OP_MFREE: return a[0] <= UINT32_MAX ? ptos_free(a[0]) : PTOS_EIMBA;
	case GEMDOS_OP_FOPEN:
	case GEMDOS_OP_FCREATE:
		path = path_at(a[0]);
		return path ? ptos_file_open(op,path,(uint16_t)a[1]) : PTOS_EIMBA;
	case GEMDOS_OP_FATTRIB:
	case GEMDOS_OP_FDELETE:
		path = path_at(a[0]);
		return path ? ptos_call(op,(uintptr_t)path,(uint16_t)a[1],(uint16_t)a[2],0) : PTOS_EIMBA;
	case GEMDOS_OP_FCLOSE: return ptos_file_close(guest_file_argument(a[0],native_descriptor));
	case GEMDOS_OP_FSYNC:
		fd = ptos_file_handle(guest_file_argument(a[0],native_descriptor));
		return fd == PTOS_EIHNDL ? fd : ptos_call(op,fd,0,0,0);
	case GEMDOS_OP_FSEEK:
		fd = ptos_file_handle(guest_file_argument(a[1],native_descriptor));
		return fd == PTOS_EIHNDL ? fd : ptos_call(op,(int32_t)a[0],fd,(int16_t)a[2],0);
	case GEMDOS_OP_FREAD:
	case GEMDOS_OP_FWRITE:
		fd = ptos_file_handle(guest_file_argument(a[0],native_descriptor));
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
		if ((a[0] == 11 && a[1] == 0x446) || (a[0] == 10 && a[1] == 0x4ba))
			return ptos_call(op,a[0],a[1],0,0);
		return PTOS_ENOSYS;
	case GEMDOS_PEXECVE: return guest_exec(a);
	case GEMDOS_OP_CCONWS:
		path = path_at(a[0]);
		return path ? ptos_call(op,(uintptr_t)path,0,0,0) : PTOS_EIMBA;
	case GEMDOS_OP_SYIELD: ptos_task_yield(); return 0;
#ifdef GEMDOS_FCNTL32
	case GEMDOS_FCNTL32:
#endif
	case GEMDOS_OP_FCNTL: return guest_fcntl(a);
	case GEMDOS_FPOLL_TIME64: return guest_poll(a);
	case 0x17d: /* Maccess over the emulated address map. */
		return a[1] <= UINT32_MAX && ptos_aes_span(a[0],a[1],a[2] == 0) ? 0 : PTOS_EIMBA;
	default: return PTOS_ENOSYS;
	}
}

static int32_t guest_launch(const uint64_t a[6])
{
	uint32_t env_size, accessory;
	const char *command = ptos_aes_launch_command(ptos_process,&env_size,&accessory);
	if (!command || a[2] > PTOS_PATH_MAX || strlen(command) >= a[2] ||
		!ptos_aes_span(a[0],20,1) || !ptos_aes_span(a[1],a[2],1)) return PTOS_EIMBA;
	uint32_t env = m68k_read_memory_32(ptos_process + BP_ENV);
	if (!ptos_aes_span(env,env_size,0)) return PTOS_EIMBA;
	memcpy((void *)(uintptr_t)a[1],command,strlen(command)+1);
	uint32_t result[] = {a[1], ptos_process + BP_TAIL, env, env_size, accessory};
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
