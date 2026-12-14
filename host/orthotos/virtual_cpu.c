/* Only virtual supervisor intervals enter Musashi. Host traps still run in user mode. */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <mint/mintbind.h>

#include "guest_cookie.h"
#include "guest_cpu.h"
#include "guest_hardware.h"
#include "guest_supervisor.h"
#include "keytbl.h"
#include "mman.h"
#include "orthotos.h"
#include "tos_errors.h"
#include "virtual_traps.h"
#include "vdi_linea.h"

enum {
	LOW_COOKIE = 0x600, LOW_RETURN = 0x620,
	LOW_HZ_200 = 0x4ba, PID_MASK = 0xffff,
	VIRTUAL_STACK_FIRST = 4096, VIRTUAL_STACK_TOP = 16384
};

struct bridge {
	BASEPAGE *bp;
	struct virtual_entry entry;
	uint32_t argument, native_sp;
	struct guest_supervisor_frame calls[GUEST_SUPER_DEPTH];
	unsigned int depth, trap;
	bool supexec;
};

struct service {
	unsigned int trap;
	uint16_t words[TRAP_FRAME_WORDS];
	uint32_t d0, d1;
	struct vdi_linea_regs linea;
};

_Static_assert(offsetof(struct virtual_entry, pc) == 62 && sizeof(struct virtual_entry) == 66,
	"native virtual entry ABI");
_Static_assert(sizeof(struct bridge) <= VIRTUAL_STACK_FIRST, "virtual bridge and guest stack are disjoint");

/* A CLONE_VM peer can use the engine on a different native stack. No guest
 * service, callback or process launch is dispatched while the engine is held. */
static struct bridge *active;
static uint32_t cpu_owner, cpu_generation;

extern long __CDECL ortho_virtual_host_trap(unsigned int trap, const uint16_t *words);
extern void __CDECL ortho_linea(BASEPAGE *bp, struct vdi_linea_regs *regs, unsigned int opcode);

static bool native_range(uint32_t address, unsigned int bytes, short mode)
{
	return address >= PTOS_MMAP_FIXED_MIN && bytes && address <= UINT32_MAX - (bytes - 1) &&
		Maccess((void *)(uintptr_t)address, bytes, mode) == 0;
}

static bool app_range(const struct bridge *vm, uint32_t address, unsigned int bytes, short mode)
{
	uintptr_t base = (uintptr_t)vm;
	uint64_t end = (uint64_t)address + bytes;
	if (vm && address < base + VIRTUAL_REGION_BYTES && end > base &&
		(address < base + VIRTUAL_STACK_FIRST || end > base + VIRTUAL_STACK_TOP))
		return false;
	return native_range(address, bytes, mode);
}

void ortho_virtual_init(BASEPAGE *bp)
{
	struct ortho_stage *stage = ortho_stage(bp);
	stage->virtual_vbr = 0;
	stage->virtual_low.bounds[0] = (uintptr_t)bp->p_hitpa;
	stage->virtual_low.bounds[1] = (uintptr_t)bp->p_tbase;
	stage->virtual_low.bounds[2] = (uintptr_t)bp->p_hitpa;
	stage->virtual_low.jar = LOW_COOKIE;
	stage->virtual_low.cookies[0] = 0x5f435055; /* _CPU */
	stage->virtual_low.cookies[1] = 20;
	stage->virtual_low.cookies[2] = 0x5f465055; /* _FPU */
	stage->virtual_low.cookies[5] = 3;
}

static long vector_access(BASEPAGE *bp, unsigned short vector, uint32_t replacement)
{
	struct ortho_stage *stage = ortho_stage(bp);
	uint32_t *slot;
	if (vector == GUEST_COOKIE_JAR / 4)
		slot = &stage->virtual_low.jar;
	else if (vector < sizeof(stage->virtual_low.vectors) / sizeof(*stage->virtual_low.vectors))
		slot = &stage->virtual_low.vectors[vector];
	else
		return TOS_ERANGE;
	uint32_t old = *slot;
	if (replacement != UINT32_MAX)
		*slot = replacement;
	return old;
}

static unsigned char *low_memory(BASEPAGE *bp, uint32_t address, unsigned int width)
{
	struct ortho_stage *stage = ortho_stage(bp);
	struct {
		uint32_t address, bytes;
		void *storage;
	} ranges[] = {
		{0, sizeof(stage->virtual_low.vectors), stage->virtual_low.vectors},
		{0x42e, sizeof(stage->virtual_low.bounds), stage->virtual_low.bounds},
		{GUEST_COOKIE_JAR, sizeof(stage->virtual_low.jar), &stage->virtual_low.jar},
		{LOW_COOKIE, sizeof(stage->virtual_low.cookies), stage->virtual_low.cookies}
	};
	for (unsigned int i = 0; i < sizeof(ranges) / sizeof(*ranges); i++) {
		uint32_t offset = address - ranges[i].address;
		if (width <= ranges[i].bytes && offset <= ranges[i].bytes - width)
			return (unsigned char *)ranges[i].storage + offset;
	}
	return NULL;
}

static bool tick_range(uint32_t address, unsigned int width)
{
	return width <= 4 && address - LOW_HZ_200 <= 4 - width;
}

static uint64_t read_memory(uint32_t address, unsigned int width)
{
	uint32_t scalar;
	const unsigned char *source = low_memory(active->bp, address, width);
	if (!source) {
		if (tick_range(address, width)) {
			scalar = Ssystem(S_GETLVAL, LOW_HZ_200, 0);
			source = (const unsigned char *)&scalar + (address - LOW_HZ_200);
		} else if (address == LOW_RETURN && width == 2) {
			return 0x4e4e; /* virtual TRAP #14 return gate */
		} else if (guest_ikbd_read(address, width, &scalar) &&
			(m68k_get_reg(NULL, M68K_REG_SR) & GUEST_SR_SUPERVISOR)) {
			return scalar;
		} else if (app_range(active, address, width, 1)) {
			source = (const unsigned char *)(uintptr_t)address;
		} else {
			m68k_virtual_bus_error(address);
			return 0;
		}
	}
	uint64_t value = 0;
	for (unsigned int i = 0; i < width; i++)
		value = (value << 8) | source[i];
	return value;
}

static void write_memory(uint32_t address, unsigned int width, uint64_t value)
{
	unsigned char *target = low_memory(active->bp, address, width);
	if (!target && guest_ikbd_write(address, width, value) &&
		(m68k_get_reg(NULL, M68K_REG_SR) & GUEST_SR_SUPERVISOR))
		return;
	if (!target && app_range(active, address, width, 0))
		target = (unsigned char *)(uintptr_t)address;
	if (!target) {
		m68k_virtual_bus_error(address);
		return;
	}
	for (unsigned int i = width; i; value >>= 8)
		target[--i] = value;
}

struct cookie_memory {
	BASEPAGE *bp;
	const struct bridge *vm;
};

static bool guest_read_long(const void *context, uint32_t address, uint32_t *value)
{
	const struct cookie_memory *memory = context;
	const unsigned char *source = low_memory(memory->bp, address, sizeof(*value));
	if (!source && app_range(memory->vm, address, sizeof(*value), 1))
		source = (const unsigned char *)(uintptr_t)address;
	if (!source) return false;
	memcpy(value, source, sizeof(*value));
	return true;
}

static bool cookie_mode(uint16_t mode)
{
	return mode == S_GETCOOKIE || mode == S_SETCOOKIE || mode == S_DELCOOKIE;
}

static long cookie_service(BASEPAGE *bp, const struct bridge *vm, uint16_t mode, uint32_t a, uint32_t b)
{
	if (mode == (uint16_t)S_INQUIRE) return (uint16_t)a == S_GETCOOKIE ? 0 : TOS_ENOSYS;
	if (mode != S_GETCOOKIE) return TOS_ENOSYS;
	struct cookie_memory memory = {bp, vm};
	uint32_t value;
	if (!guest_cookie_lookup(guest_read_long, &memory, a, &value)) return -1;
	if (!b) return value;
	unsigned char *target = low_memory(bp, b, sizeof(value));
	if (!target && app_range(vm, b, sizeof(value), 0))
		target = (unsigned char *)(uintptr_t)b;
	if (!target) return TOS_EIMBA;
	memcpy(target, &value, sizeof(value));
	return 0;
}

static bool virtual_ssystem_mode(uint16_t mode)
{
	return cookie_mode(mode) || (mode >= S_GETLVAL && mode <= S_SETBVAL);
}

static long virtual_ssystem(uint16_t mode, uint32_t a, uint32_t b)
{
	if (cookie_mode(mode) || (mode == (uint16_t)S_INQUIRE && cookie_mode((uint16_t)a)))
		return cookie_service(active->bp, active, mode, a, b);
	if (mode == (uint16_t)S_INQUIRE)
		return 0;
	if (mode >= S_GETLVAL && mode <= S_GETBVAL) {
		unsigned int width = 4 >> (mode - S_GETLVAL);
		if (low_memory(active->bp, a, width) || tick_range(a, width)) return read_memory(a, width);
		return TOS_EINVAL;
	}
	if (mode >= S_SETLVAL && mode <= S_SETBVAL) {
		unsigned int width = 4 >> (mode - S_SETLVAL);
		if (width == 4 && a == LOW_HZ_200) return TOS_EACCDN;
		if (!low_memory(active->bp, a, width)) return TOS_EINVAL;
		write_memory(a, width, b);
		return 0;
	}
	return TOS_ENOSYS;
}

unsigned int m68k_read_memory_8(unsigned int a) { return read_memory(a, 1); }
unsigned int m68k_read_memory_16(unsigned int a) { return read_memory(a, 2); }
unsigned int m68k_read_memory_32(unsigned int a) { return read_memory(a, 4); }
uint64_t m68k_read_memory_64(unsigned int a) { return read_memory(a, 8); }
void m68k_write_memory_8(unsigned int a, unsigned int v) { write_memory(a, 1, v); }
void m68k_write_memory_16(unsigned int a, unsigned int v) { write_memory(a, 2, v); }
void m68k_write_memory_32(unsigned int a, unsigned int v) { write_memory(a, 4, v); }
void m68k_write_memory_64(unsigned int a, uint64_t v) { write_memory(a, 8, v); }

static void defer(unsigned int trap)
{
	active->trap = trap;
	m68k_end_timeslice();
}

void dispatch_gemdos_trap(void) { defer(GEMDOS_TRAP); }
void dispatch_gem_trap(void) { defer(GEM_TRAP); }
void dispatch_bios_trap(void) { defer(BIOS_TRAP); }
void dispatch_xbios_trap(void) { defer(XBIOS_TRAP); }
void dispatch_line_a(void) { defer(LINE_A); }
void dispatch_line_f(void) { defer(LINE_F); }

static void native_boundary(void)
{
	if (!active->depth && !(m68k_get_reg(NULL, M68K_REG_SR) & GUEST_SR_SUPERVISOR))
		m68k_end_timeslice();
}

static long begin_call(struct bridge *vm, uint32_t function)
{
	if ((function & 1) || !app_range(vm, function, 2, 1))
		return TOS_EIMBA;
	if (vm->depth == GUEST_SUPER_DEPTH)
		return TOS_ENSMEM;
	uint32_t sr = m68k_get_reg(NULL, M68K_REG_SR);
	uint32_t sp = m68k_get_reg(NULL, sr & GUEST_SR_SUPERVISOR ? M68K_REG_SP : M68K_REG_ISP);
	if (sp < 4 || (sp & 1) || !app_range(vm, sp - 4, 4, 0))
		return TOS_EIMBA;
	vm->calls[vm->depth++] = guest_supervisor_save();
	m68k_set_reg(M68K_REG_SR, sr | GUEST_SR_SUPERVISOR);
	m68k_set_reg(M68K_REG_SP, sp - 4);
	m68k_write_memory_32(sp - 4, LOW_RETURN);
	m68k_set_reg(M68K_REG_PC, function);
	return 0;
}

static uint32_t long_arg(const uint16_t *words)
{
	return ((uint32_t)words[0] << 16) | words[1];
}

struct bridge *__CDECL ortho_virtual_prepare(BASEPAGE *bp, struct virtual_entry *entry)
{
	uint32_t sp = (uintptr_t)(entry + 1);
	uint32_t pc = entry->pc;
	if (pc < 2 || !native_range(pc - 2, 2, 1) || !native_range(sp, 6, 1)) {
		entry->regs[0] = TOS_EIMBA;
		return NULL;
	}
	const uint16_t *words = (const uint16_t *)(uintptr_t)sp;
	uint16_t trap = *(const uint16_t *)(uintptr_t)(pc - 2) & 15;
	uint32_t arg = long_arg(words + 1);
	if (trap == BIOS_TRAP && words[0] == 5 && native_range(sp, 8, 1)) {
		entry->regs[0] = vector_access(bp, words[1], long_arg(words + 2));
		return NULL;
	}
	if (trap == GEMDOS_TRAP && words[0] == 0x154) {
		entry->regs[0] = native_range(sp, 12, 1) ?
			cookie_service(bp, NULL, words[1], long_arg(words + 2), long_arg(words + 4)) : TOS_EIMBA;
		return NULL;
	}
	bool supexec = trap == XBIOS_TRAP && words[0] == 38;
	if (!supexec && (trap != GEMDOS_TRAP || words[0] != 0x20)) {
		entry->regs[0] = TOS_EINVFN;
		return NULL;
	}
	if (!supexec && arg == 1) {
		entry->regs[0] = 0;
		return NULL;
	}
	if ((arg & 1) || (supexec && !native_range(arg, 2, 1)) ||
		(!supexec && arg && (arg < 4 || !native_range(arg - 4, 4, 0)))) {
		entry->regs[0] = TOS_EIMBA;
		return NULL;
	}
	long address = trap_1_wllllll(GEMDOS_MMAP, 0, VIRTUAL_REGION_BYTES, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS | MAP_SCOPED, -1, 0);
	if (address <= 0) {
		entry->regs[0] = address < 0 ? address : TOS_ENSMEM;
		return NULL;
	}
	struct bridge *vm = (struct bridge *)(uintptr_t)address;
	vm->bp = bp;
	vm->entry = *entry;
	vm->argument = arg;
	vm->native_sp = sp;
	vm->supexec = supexec;
	return vm;
}

static bool copy_trap_words(const struct bridge *vm, unsigned int trap, uint32_t sp,
	uint16_t words[TRAP_FRAME_WORDS])
{
	if ((sp & 1) || !app_range(vm, sp, 2, 1)) return false;
	const uint16_t *stack = (const uint16_t *)(uintptr_t)sp;
	uint16_t opcode = stack[0];
	unsigned int required = trap_words(trap, opcode);
	if (!app_range(vm, sp, required * 2, 1)) return false;
	memset(words, 0, TRAP_FRAME_WORDS * sizeof(*words));
	memcpy(words, stack, required * sizeof(*words));
	words[0] = opcode;
	/* Rwabs uses a LONG record number after the legacy arguments when
	 * recno is -1. Falcon Setscreen adds a mode WORD for resolution 3. */
	unsigned int extension = 0;
	if (trap == BIOS_TRAP && opcode == 4 && words[5] == UINT16_MAX)
		extension = 2;
	if (trap == XBIOS_TRAP && opcode == 5 && words[5] == 3)
		extension = 1;
	if (extension) {
		if (!app_range(vm, sp, (required + extension) * 2, 1)) return false;
		memcpy(words + required, stack + required, extension * sizeof(*words));
	}
	return true;
}

static void capture_service(struct bridge *vm, struct service *service)
{
	unsigned int trap = vm->trap;
	uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
	uint32_t pc = m68k_get_reg(NULL, M68K_REG_PC);
	uint32_t result;
	service->trap = 0;
	if (!trap) return;
	if (trap == XBIOS_TRAP && pc == LOW_RETURN + 2 && vm->depth) {
		guest_supervisor_restore(vm->calls[--vm->depth]);
		return;
	}
	if (trap == GEM_TRAP) {
		service->trap = trap;
		service->d0 = m68k_get_reg(NULL, M68K_REG_D0);
		service->d1 = m68k_get_reg(NULL, M68K_REG_D1);
		return;
	}
	if (trap == LINE_A) {
		service->trap = trap;
		service->d0 = m68k_get_reg(NULL, M68K_REG_IR);
		service->linea = (struct vdi_linea_regs){
			.d0 = m68k_get_reg(NULL, M68K_REG_D0), .d1 = m68k_get_reg(NULL, M68K_REG_D1),
			.d2 = m68k_get_reg(NULL, M68K_REG_D2), .a0 = m68k_get_reg(NULL, M68K_REG_A0),
			.a1 = m68k_get_reg(NULL, M68K_REG_A1), .a2 = m68k_get_reg(NULL, M68K_REG_A2)
		};
		return;
	}
	if (trap == LINE_F) {
		m68k_pulse_halt();
		return;
	}

	if (!copy_trap_words(vm, trap, sp, service->words)) {
		m68k_set_reg(M68K_REG_D0, TOS_EIMBA);
		return;
	}
	uint16_t opcode = service->words[0];
	if (trap == GEMDOS_TRAP && opcode == 0x20) {
		uint32_t stack = long_arg(service->words + 1);
		unsigned int sr = m68k_get_reg(NULL, M68K_REG_SR);
		bool changing_stack = stack > 1 && !(sr & GUEST_SR_SUPERVISOR);
		result = changing_stack && ((stack & 1) || stack < 4 ||
			!app_range(vm, stack - 4, 4, 0)) ? TOS_EIMBA : guest_supervisor_switch(stack);
	} else if (trap == XBIOS_TRAP && opcode == 38) {
		result = begin_call(vm, long_arg(service->words + 1));
		if ((int32_t)result >= 0) return;
	} else if (trap == BIOS_TRAP && opcode == 5) {
		result = vector_access(vm->bp, service->words[1], long_arg(service->words + 2));
	} else if (trap == GEMDOS_TRAP && opcode == 0x154 &&
		(virtual_ssystem_mode(service->words[1]) || (service->words[1] == (uint16_t)S_INQUIRE &&
		virtual_ssystem_mode(service->words[3])))) {
		result = virtual_ssystem(service->words[1], long_arg(service->words + 2), long_arg(service->words + 4));
	} else {
		service->trap = trap;
		return;
	}
	m68k_set_reg(M68K_REG_D0, result);
}

static long service_call(struct bridge *vm, struct service *service)
{
	if (service->trap == GEM_TRAP)
		return ortho_gem(service->d0, (void *)(uintptr_t)service->d1, vm->bp);
	if (service->trap == LINE_A) {
		ortho_linea(vm->bp, &service->linea, service->d0);
		return service->linea.d0;
	}
	return ortho_virtual_host_trap(service->trap, service->words);
}

static void restore_service(const struct service *service, long result)
{
	if (!service->trap) return;
	m68k_set_reg(M68K_REG_D0, result);
	if (service->trap != LINE_A) return;
	const struct vdi_linea_regs *regs = &service->linea;
	m68k_set_reg(M68K_REG_D1, regs->d1);
	m68k_set_reg(M68K_REG_D2, regs->d2);
	m68k_set_reg(M68K_REG_A0, regs->a0);
	m68k_set_reg(M68K_REG_A1, regs->a1);
	m68k_set_reg(M68K_REG_A2, regs->a2);
}

static void initialize_cpu(struct bridge *vm)
{
	m68k_init();
	m68k_set_cpu_type(M68K_CPU_TYPE_68020);
	m68k_pulse_reset();
	m68k_set_reg(M68K_REG_VBR, ortho_stage(vm->bp)->virtual_vbr);
	m68k_set_instr_hook_callback(native_boundary);
	m68k_set_reg(M68K_REG_SR, vm->entry.ccr & 31);
	m68k_set_reg(M68K_REG_ISP, (uintptr_t)vm + VIRTUAL_STACK_TOP);
	for (unsigned int i = 0; i < 15; i++)
		m68k_set_reg(M68K_REG_D0 + i, vm->entry.regs[i]);
	m68k_set_reg(M68K_REG_SP, vm->native_sp);
	m68k_set_reg(M68K_REG_PC, vm->entry.pc);
	m68k_set_reg(M68K_REG_D0, vm->supexec ? begin_call(vm, vm->argument) : guest_supervisor_switch(vm->argument));
}

static void lock_cpu(uint32_t owner)
{
	for (;;) {
		uint32_t held = 0;
		if (__atomic_compare_exchange_n(&cpu_owner, &held, owner, false,
			__ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
		/* SIGKILL can still interrupt a peer here. Use the complete launch
		 * token in the exchange so a stale check cannot evict a new owner. */
		if (Pkill(held & PID_MASK, 0) == TOS_EFILNF &&
			__atomic_compare_exchange_n(&cpu_owner, &held, owner, false,
				__ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
			m68k_abandon_slice();
			return;
		}
		Syield();
	}
}

struct virtual_entry *__CDECL ortho_virtual_run(struct bridge *vm)
{
	unsigned int size = m68k_context_size();
	uint32_t context[(size + 3) / 4];
	struct service service = {0};
	long result = 0;
	bool starting = true;
	struct virtual_entry *target = NULL;
	long pid = Pgetpid();
	if (pid <= 0 || pid > PID_MASK) Pterm(TOS_EACCDN);
	uint32_t owner = (__atomic_add_fetch(&cpu_generation, 1, __ATOMIC_RELAXED) << 16) | (uint32_t)pid;

	/* Suspend only the emulated CPU state across native syscalls. A scoped
	 * bridge mapping is reclaimed by the kernel on exit or image replacement. */
	for (;;) {
		long signals = Psigblock(-1L);
		lock_cpu(owner);
		active = vm;
		if (starting) {
			memset(context, 0, size);
			m68k_set_context(context);
			initialize_cpu(vm);
			starting = false;
		} else {
			m68k_set_context(context);
			restore_service(&service, result);
		}
		bool done = !vm->depth && !(m68k_get_reg(NULL, M68K_REG_SR) & GUEST_SR_SUPERVISOR);
		if (done) {
			uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
			uint32_t pc = m68k_get_reg(NULL, M68K_REG_PC);
			const unsigned int space = sizeof(*target) + 10;
			if (sp >= space && !(sp & 1) && !(pc & 1) &&
				app_range(vm, sp - space, space, 0) && app_range(vm, pc, 2, 1)) {
				target = (struct virtual_entry *)(uintptr_t)(sp - sizeof(*target));
				/* Supexec is a host call boundary. Its callback only returns D0. */
				*target = vm->entry;
				if (!vm->supexec) {
					for (unsigned int i = 1; i < 15; i++)
						target->regs[i] = m68k_get_reg(NULL, M68K_REG_D0 + i);
					target->ccr = m68k_get_reg(NULL, M68K_REG_SR) & 31;
				}
				target->regs[0] = m68k_get_reg(NULL, M68K_REG_D0);
				target->pc = pc;
				ortho_stage(vm->bp)->virtual_vbr = m68k_get_reg(NULL, M68K_REG_VBR);
			}
		} else {
			vm->trap = 0;
			m68k_execute(PARATOS_GUEST_SLICE);
			capture_service(vm, &service);
			m68k_get_context(context);
		}
		bool stopped = m68k_is_stopped();
		active = NULL;
		__atomic_store_n(&cpu_owner, 0, __ATOMIC_RELEASE);
		Psigsetmask(signals);
		if (target) return target;
		if (done || stopped) Pterm(TOS_EXCPT);
		if (service.trap)
			result = service_call(vm, &service);
		else
			Syield();
	}
}
