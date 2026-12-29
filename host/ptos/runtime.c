#include <setjmp.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include "aes_classic.h"
#include "../../guest_cpu.h"
#include "host.h"
#include "native.h"
#include "memory.h"
#include "guest.h"
#include "tasks.h"
#include "filesystem.h"
#include "signals.h"
#include "vdi.h"
#include "../../tos_errors.h"

#if UINTPTR_MAX == UINT32_MAX
_Static_assert(sizeof(ptos_clone_args) == 32 && offsetof(ptos_clone_args, child_pid) == 28,
	"pTOS Pclone v1 layout");
#endif

/* The clone shares Musashi and the allocator. The kernel owns each PROCESS's
 * PID, descriptors and directories. Switch the shared emulator only outside
 * m68k_execute(). */
enum {
	SUPER_STACK_BYTES = 4096,
	SUPER_SLOTS = PTOS_SUPER_STACK_BYTES / SUPER_STACK_BYTES,
	NATIVE_STACK_BYTES = 64 * 1024
};

typedef struct task {
	struct task *next, *parent;
	void *cpu;
	void *io_buffer;
	ptos_clone_streams *streams;
	ptos_directories dirs;
	ptos_search_state search;
	ptos_super_state super;
	guest_signals signals;
	jmp_buf fault_return;
#ifdef PARATOS_NATIVE_AES
	jmp_buf *callback_fault;
	uint32_t callback_return_pc;
	int callback_returned, callback_failed, callback_terminating;
	uint16_t callback_exit_status;
	unsigned callback_depth;
	ptos_stack_range callback_guest_stack;
#endif
	uint32_t bp, env;
	int32_t stack, pid;
	unsigned super_slot, lock_id, dependents;
	uint16_t status;
	int done, retained, synchronous, fault_active, suspended, native_exit;
} task;

/* These records retain shared emulator resources. The kernel tracks and
 * publishes PID relationships and collects exit status through Pwaitpid. */
static task *active, *root, *children;
static unsigned cpu_lock;
static unsigned lock_generation;
static int32_t lock_pids[SUPER_SLOTS];
static int in_slice;
static void (*pending_trap)(void);

static void finish(task *t);
uint32_t ptos_aes_callback_stack_top;
#ifdef PARATOS_NATIVE_AES
static uint32_t callback_stack_top(const task *t);
#endif

static void lock_cpu(task *t)
{
	for (;;)
	{
		unsigned held = 0;
		if (__atomic_compare_exchange_n(&cpu_lock, &held, t->lock_id,
			0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;

		int32_t pid = __atomic_load_n(&lock_pids[held % SUPER_SLOTS], __ATOMIC_ACQUIRE);
		/* Fatal cancellation can terminate a native PROCESS at any syscall.
		 * The kernel reports when an executing PID is gone. Check the unique
		 * launch token again before taking over a lock it could have released. */
		if (pid && ptos_call(GEMDOS_OP_PKILL, pid, 0, 0, 0) == TOS_EFILNF &&
			__atomic_compare_exchange_n(&cpu_lock, &held, t->lock_id,
				0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		{
			m68k_abandon_slice();
			task *departed = active;
			if (departed) departed->suspended = 1; /* reaping still requires kernel stack release */
			active = NULL;
#ifdef PARATOS_NATIVE_AES
			ptos_aes_callback_stack_top = 0;
#endif
			in_slice = 0;
			pending_trap = NULL;
			if (departed == root && departed)
			{
#ifdef PARATOS_NATIVE_AES
				ptos_aes_classic_abandon(departed);
#endif
				finish(departed);
				free(departed->cpu);
				departed->cpu = NULL;
			}
			return;
		}
		ptos_call(GEMDOS_OP_SYIELD, 0, 0, 0, 0);
	}
}

static void unlock_cpu(void)
{
	__atomic_store_n(&cpu_lock, 0, __ATOMIC_RELEASE);
}

_Noreturn void ptos_fault(uint32_t address, const char *reason)
{
	m68k_abandon_slice();
	fprintf(stderr, "Paratos: %s at guest address %08lx\n", reason, (unsigned long)address);
#ifdef PARATOS_NATIVE_AES
	if (active && active->callback_fault) {
		active->callback_failed = 1;
		longjmp(*active->callback_fault, 1);
	}
#endif
	if (active && active->fault_active)
	{
		fprintf(stderr, "guest PC=%08lx SP=%08lx SR=%04lx\n",
			(unsigned long)m68k_get_reg(NULL, M68K_REG_PC),
			(unsigned long)m68k_get_reg(NULL, M68K_REG_SP),
			(unsigned long)m68k_get_reg(NULL, M68K_REG_SR));
		longjmp(active->fault_return, 1);
	}
	exit(1);
	__builtin_unreachable();
}

int ptos_defer_trap(void (*dispatch)(void))
{
	if (!in_slice) return 0;
	pending_trap = dispatch;
	m68k_end_timeslice();
	return 1;
}

static void select_task(task *t)
{
	active = t;
#ifdef PARATOS_NATIVE_AES
	ptos_aes_callback_stack_top = t->callback_depth ? callback_stack_top(t) : 0;
#endif
	ptos_process = t->bp;
	ptos_use_super_state(&t->super, PTOS_SUPER_STACK_END - t->super_slot * SUPER_STACK_BYTES);
	ptos_filesystem_select(t == root ? NULL : &t->search);
	ptos_signal_bind(&t->signals, t->pid);
	ptos_finished = t->done;
	ptos_status = t->status;
}

static void suspend(void)
{
	m68k_get_context(active->cpu);
	active->suspended = 1;
	active = NULL;
#ifdef PARATOS_NATIVE_AES
	ptos_aes_callback_stack_top = 0;
#endif
	unlock_cpu();
}

static void resume(task *t)
{
	lock_cpu(t);
	select_task(t);
	m68k_set_context(t->cpu);
	t->suspended = 0;
}

static int have_peer(void)
{
	if (root != active && !root->done) return 1;
	for (task *t = children; t; t = t->next)
		if (t != active && !t->done) return 1;
	return 0;
}

void ptos_task_yield(void)
{
	task *t = active;
	int switch_cpu = t && have_peer() && !ptos_in_overlay();
	if (switch_cpu) suspend();
	ptos_call(GEMDOS_OP_SYIELD, 0, 0, 0, 0);
	if (switch_cpu) resume(t);
}

static task *begin_io(void *buffer)
{
	task *t = active;
	if (!t || ptos_in_overlay()) return NULL;
	/* Some native console calls can Pterm on Ctrl-C. Let the other
	 * guests acquire the CPU lock even if this call never returns. */
	t->io_buffer = buffer;
	suspend();
	return t;
}

static void end_io(task *t)
{
	if (!t) return;
	resume(t);
	t->io_buffer = NULL;
}

#ifdef PARATOS_NATIVE_AES
void ptos_task_aes_wait(void (*operation)(void *), void *argument)
{
	task *t = begin_io(NULL);
	operation(argument);
	end_io(t);
}

void *ptos_task_aes_owner(void)
{
	return active;
}

int ptos_task_aes_in_callback(void)
{
	return active && active->callback_return_pc;
}

int ptos_task_aes_callback_return(void)
{
	if (!ptos_task_aes_in_callback() ||
	    m68k_get_reg(NULL, M68K_REG_PPC) != active->callback_return_pc)
		return 0;
	active->callback_returned = 1;
	m68k_end_timeslice();
	return 1;
}

static uint32_t callback_stack_top(const task *t)
{
	return PTOS_SUPER_STACK_END +
	       (t->super_slot * PTOS_AES_CALLBACK_NESTING + t->callback_depth) *
	       PTOS_AES_CALLBACK_SLOT_BYTES;
}

uint32_t ptos_task_aes_stack_top_for(const void *owner, unsigned index)
{
	const task *t = owner;
	return t && index < t->callback_depth ?
		callback_stack_top(t) - index * PTOS_AES_CALLBACK_SLOT_BYTES : 0;
}

uint32_t ptos_task_aes_next_stack_top(const void *owner)
{
	const task *t = owner;
	return t && t->callback_depth < PTOS_AES_CALLBACK_NESTING ?
		callback_stack_top(t) + PTOS_AES_CALLBACK_SLOT_BYTES : 0;
}

uint32_t ptos_task_aes_stack_bytes(const void *owner, uint32_t address)
{
	const task *t = owner;
	if (!t || !t->callback_depth) return 0;
	const uint32_t top = callback_stack_top(t);
	const uint32_t first = top - t->callback_depth * PTOS_AES_CALLBACK_SLOT_BYTES;
	if (address < first || address >= top) return 0;
	const uint32_t offset = (address - first) % PTOS_AES_CALLBACK_SLOT_BYTES;
	return offset >= PTOS_AES_CALLBACK_GUARD_BYTES ? PTOS_AES_CALLBACK_SLOT_BYTES - offset : 0;
}

void ptos_task_aes_check_span(uint32_t address, unsigned width)
{
	if (address >= PTOS_ALLOC_START ||
	    (address < PTOS_SUPER_STACK_END && width <= PTOS_SUPER_STACK_END - address))
		return;
	if (width <= ptos_task_aes_stack_bytes(active, address)) return;
	ptos_fault(address, "guest access outside its AES callback stack");
}

static int on_callback_stack(uint32_t sp)
{
	return sp >= ptos_aes_callback_stack_top - PTOS_AES_CALLBACK_STACK_BYTES &&
	       sp <= ptos_aes_callback_stack_top;
}

static int in_stack(ptos_stack_range stack, uint32_t sp)
{
	return stack.bottom && sp >= stack.bottom && sp <= stack.top;
}

static int loads_guest_stack(void)
{
	if (!in_slice) return 0;
	const uint16_t opcode = m68k_get_reg(NULL, M68K_REG_IR);
	const unsigned source = opcode & 63;
	const int sp_adjustment = source == 31 || source == 39 || source == 47 || source == 55;
	/* Inspect the instruction that just changed A7. MOVEA and LEA
	 * can nominate a new stack; ordinary pushes and relative growth
	 * must remain in the current stack. */
	if ((opcode & 0xffc0) == 0x2e40) /* MOVEA.L to A7 */
		return !sp_adjustment;
	if ((opcode & 0xffc0) == 0x4fc0) /* LEA to A7 */
		return source != 23 && !sp_adjustment;
	return (opcode & 0xfff8) == 0xcf48 || (opcode & 0xf1ff) == 0xc14f ||
	       (opcode & 0xf1ff) == 0xc18f; /* EXG involving A7 */
}

void ptos_task_aes_check_sp(void)
{
	const uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
	/* Instruction fetches also reach this check, including the fetch
	 * after an instruction that changed A7 without accessing data. */
	if (on_callback_stack(sp)) {
		active->callback_guest_stack = (ptos_stack_range){0};
		return;
	}
	if (in_stack(active->super.callback_stack, sp) || in_stack(active->callback_guest_stack, sp))
		return;
	if (loads_guest_stack()) {
		const uint32_t bottom = ptos_stack_allocation_base(sp);
		if (bottom && sp - bottom >= 4) {
			active->callback_guest_stack = (ptos_stack_range){bottom, sp};
			return;
		}
	}
	ptos_fault(sp, "guest AES callback stack pointer out of bounds");
}

void ptos_task_aes_super_stack(uint32_t sp)
{
	if (!ptos_aes_callback_stack_top || on_callback_stack(sp)) return;
	/* Only the supervisor traps may authorize use of the task's
	 * supervisor slot. They can also switch to a guest allocation. */
	const uint32_t supervisor = PTOS_SUPER_STACK_END - active->super_slot * SUPER_STACK_BYTES;
	const uint32_t bottom = sp > supervisor - SUPER_STACK_BYTES && sp <= supervisor ?
	                        supervisor - SUPER_STACK_BYTES : ptos_stack_allocation_base(sp);
	if (!bottom || sp < bottom + 4)
		ptos_fault(sp, "invalid guest AES callback supervisor stack");
	active->super.callback_stack = (ptos_stack_range){bottom, sp};
}

_Noreturn void ptos_task_aes_terminate(uint16_t status)
{
	active->callback_exit_status = status;
	active->callback_terminating = 1;
	longjmp(*active->callback_fault, 1);
	__builtin_unreachable();
}

int ptos_task_aes_finish_callback(void)
{
	if (!active || (!active->callback_failed && !active->callback_terminating)) return 0;
	/* The native renderer has unwound. A nested call first unwinds its
	 * enclosing guest callback. Only the outer trap terminates the task. */
	if (active->callback_fault)
		longjmp(*active->callback_fault, 1);
	if (active->callback_terminating) {
		const uint16_t status = active->callback_exit_status;
		active->callback_terminating = 0;
		ptos_terminate(status);
		return 1;
	}
	if (active->fault_active)
		longjmp(active->fault_return, 1);
	exit(1);
	__builtin_unreachable();
}

/* Share the CPU snapshot, trap loop and fault unwind. Encoded argument
 * frames leave the top of their callback slot available for payloads. */
static int16_t run_aes_callback(task *owner, uint32_t code, const void *parmblock,
                                const void *args, uint32_t bytes, uint32_t limit, volatile int16_t state,
                                int16_t *interrupted)
{
	enum { PARMBLK_BYTES = 30, USER_FRAME = 40, CALL_OVERHEAD = 6 };
	const uint32_t top = ptos_task_aes_next_stack_top(owner);
	if (args && (!top || limit > top || limit < top - PTOS_AES_CALLBACK_STACK_BYTES + bytes + CALL_OVERHEAD))
		return state;
	_Static_assert(SUPER_SLOTS * PTOS_AES_CALLBACK_NESTING * PTOS_AES_CALLBACK_SLOT_BYTES ==
	               PTOS_AES_CALLBACK_ARENA_BYTES, "AES callback stacks must match task slots");
	if (owner->callback_failed || owner->callback_terminating ||
	    owner->callback_depth == PTOS_AES_CALLBACK_NESTING) return state;
	void *cpu = malloc(m68k_context_size());
	if (!cpu) return state;
	m68k_get_context(cpu);
	const ptos_super_state saved_super = owner->super;
	const ptos_stack_range saved_guest_stack = owner->callback_guest_stack;
	const uint32_t previous_return_pc = owner->callback_return_pc;
	jmp_buf *const previous_fault = owner->callback_fault;
	jmp_buf fault;
	++owner->callback_depth;
	ptos_aes_callback_stack_top = callback_stack_top(owner);
	owner->super.callback_stack = (ptos_stack_range){0};
	owner->callback_guest_stack = (ptos_stack_range){0};
	const uint32_t end = args ? limit : top;
	const uint32_t frame = end - (args ? bytes + CALL_OVERHEAD : USER_FRAME);
	owner->callback_fault = &fault;
	owner->callback_return_pc = end - 2;
	owner->callback_returned = 0;
	int16_t result = state;
	if (!setjmp(fault)) {
		m68k_set_reg(M68K_REG_SP, frame);
		m68k_write_memory_32(frame, owner->callback_return_pc);
		if (args) {
			memcpy((void *)(uintptr_t)(frame + 4), args, bytes);
		} else {
			m68k_write_memory_32(frame + 4, frame + 8);
			memcpy((void *)(uintptr_t)(frame + 8), parmblock, PARMBLK_BYTES);
		}
		m68k_write_memory_16(owner->callback_return_pc, 0x4e42); /* TRAP #2 */
		m68k_set_reg(M68K_REG_PC, code);
		while (!owner->callback_returned && !ptos_finished) {
			in_slice = 1;
			m68k_execute(PARATOS_GUEST_SLICE);
			in_slice = 0;
			if (m68k_is_halted())
				ptos_fault(m68k_get_reg(NULL, M68K_REG_PC), "guest CPU halted");
			if (pending_trap) {
				void (*dispatch)(void) = pending_trap;
				pending_trap = NULL;
				dispatch();
			}
			if (!owner->callback_returned && !ptos_finished) {
				ptos_signal_deliver();
				if (!ptos_finished && have_peer()) ptos_task_yield();
			}
		}
		if (owner->callback_returned) {
			result = (int16_t)m68k_get_reg(NULL, M68K_REG_D0);
			*interrupted = 0;
		}
	}
	in_slice = 0;
	pending_trap = NULL;
	--owner->callback_depth;
	ptos_aes_callback_stack_top = owner->callback_depth ? callback_stack_top(owner) : 0;
	owner->callback_fault = previous_fault;
	owner->callback_return_pc = previous_return_pc;
	owner->callback_returned = 0;
	owner->super = saved_super;
	owner->callback_guest_stack = saved_guest_stack;
	m68k_set_context(cpu);
	free(cpu);
	return result;
}

static int16_t aes_callback(task *owner, uint32_t image, uint32_t code,
                            const void *parmblock, const void *args, uint32_t bytes, uint32_t limit,
                            int16_t state, int16_t *interrupted)
{
	*interrupted = args != NULL;
	if (!owner || ptos_guest_bytes_for(owner, code) < 2 ||
	    owner->pid != ptos_call(GEMDOS_OP_PGETPID, 0, 0, 0, 0))
		return state;
	const int suspended = owner->suspended;
	if (suspended) resume(owner);
	if (active == owner && ptos_process == image)
		state = run_aes_callback(owner, code, parmblock, args, bytes, limit, state, interrupted);
	if (owner->callback_failed || owner->callback_terminating) *interrupted = 1;
	if (suspended) suspend();
	return state;
}

int16_t ptos_task_aes_userdef(void *context, uint32_t image, uint32_t code,
                             const void *parmblock, int16_t state, int16_t *interrupted)
{
	return aes_callback(context, image, code, parmblock, NULL, 0, 0, state, interrupted);
}

int16_t ptos_task_aes_call(void *owner, uint32_t image, uint32_t code,
                          const void *args, uint32_t bytes, uint32_t limit, int16_t *interrupted)
{
	return aes_callback(owner, image, code, NULL, args, bytes, limit, 0, interrupted);
}

#endif

int32_t ptos_task_io(uint16_t fn, intptr_t a, intptr_t b, intptr_t c, void *buffer)
{
	return ptos_task_io4(fn, a, b, c, 0, buffer);
}

int32_t ptos_task_io4(uint16_t fn, intptr_t a, intptr_t b, intptr_t c, intptr_t d, void *buffer)
{
	/* Staging can use native syscalls after the previous guest trap's
	 * signal checkpoint. A native callback may have already consumed the
	 * pending kernel signal, so a blocking call cannot wait for it again. */
	int poll_interrupted = 0;
	switch (fn)
	{
	case GEMDOS_OP_FPOLL_TIME64:
	case GEMDOS_OP_FPOLL:
		poll_interrupted = (c || d) && ptos_signal_pending();
		if (poll_interrupted) c = d = 0; /* report any ready descriptors first */
		break;
	case GEMDOS_OP_FSELECT:
		if (ptos_signal_pending()) return TOS_EINTR;
		break;
	case GEMDOS_OP_FREAD: case GEMDOS_OP_FWRITE:
		if (b && ptos_signal_pending()) return TOS_EINTR;
		break;
	case GEMDOS_OP_CCONIN: case GEMDOS_OP_CAUXIN: case GEMDOS_OP_CRAWCIN:
	case GEMDOS_OP_CNECIN: case GEMDOS_OP_CCONOUT: case GEMDOS_OP_CAUXOUT:
	case GEMDOS_OP_CPRNOUT: case GEMDOS_OP_CRAWIO: case GEMDOS_OP_CCONWS:
	case GEMDOS_OP_CCONRS:
		if (ptos_signal_pending()) return TOS_EINTR;
		break;
	}
	task *t = begin_io(buffer);
	int32_t result = ptos_call(fn, a, b, c, d);
	end_io(t);
	return poll_interrupted && result == 0 ? TOS_EINTR : result;
}

int32_t ptos_task_socket_io(uint16_t fn, intptr_t a, intptr_t b, intptr_t c,
	intptr_t d, intptr_t e, intptr_t f, void *buffer)
{
	if (ptos_signal_pending()) return TOS_EINTR;
	task *t = begin_io(buffer);
	int32_t result = ptos_native_call6(fn, a, b, c, d, e, f);
	end_io(t);
	return result;
}


int32_t ptos_task_bios_io(uint16_t fn, uint16_t device, uint16_t value)
{
	if (ptos_signal_pending()) return TOS_EINTR;
	task *t = begin_io(NULL);
	int32_t result = ptos_bios_call(fn, device, value);
	end_io(t);
	return result;
}

int ptos_task_active_image(uint32_t bp)
{
	if (root && root->retained && root->bp == bp) return 1;
	for (task *t = children; t; t = t->next)
		if (t->retained && t->bp == bp) return 1;
	return 0;
}

int ptos_task_active_environment(uint32_t address)
{
	if (root && root->retained && root->env == address) return 1;
	for (task *t = children; t; t = t->next)
		if (t->retained && t->env == address) return 1;
	return 0;
}

static void finish(task *t)
{
	guest_signal_discard(&t->signals);
	ptos_drop_process(t->bp);
	t->done = 1;

	/* Keep each ancestor's image while a descendant can read p_parent. */
	while (t && t->done && t->retained && !t->dependents)
	{
		task *parent = t->parent;
		t->retained = 0;
		t->parent = NULL;
		ptos_free_owned(t->bp);
		if (parent) parent->dependents--;
		t = parent;
	}
}

static void reap_finished(void)
{
	for (task **at = &children; *at; )
	{
		task *t = *at;
		if (t->stack && (t->done || t->suspended))
		{
			/* A live startup stack is held by the kernel, even after the
			 * worker unlocks. This also works for kernel-reaped orphans
			 * whose PROCESS status is unavailable to this caller. */
			int32_t r = ptos_call(GEMDOS_OP_MFREE, t->stack, 0, 0, 0);
			if (r == 0)
			{
				t->stack = 0;
#ifdef PARATOS_NATIVE_AES
				ptos_aes_classic_abandon(t);
#endif
				if (!t->done)
				{
					/* The kernel closed the suspended PROCESS's resources.
					 * finish() still closes workstations in shared libvdi. */
					t->native_exit = 1;
					free(t->io_buffer);
					t->io_buffer = NULL;
					for (task *peer = children; peer; peer = peer->next)
						if (peer->parent == t) peer->synchronous = 0;
					finish(t);
				}
			}
			else if (r != -1) ptos_fault(t->bp, "cannot release native guest stack");
		}
		if (t->stack || t->retained || t->synchronous)
		{
			at = &t->next;
			continue;
		}
		*at = t->next;
		ptos_filesystem_retire(&t->search);
		free(t->streams);
		free(t->cpu);
		free(t);
	}
}

static void run(task *t)
{
	t->fault_active = 1;
	if (setjmp(t->fault_return))
	{
		in_slice = 0;
		pending_trap = NULL;
		t->status = 255;
	}
	else
	{
		if (t != root)
		{
			ptos_signal_reset_child();
			int32_t dirs = ptos_restore_directories(&t->dirs);
			int32_t files = ptos_clone_streams_install(t->streams);
			free(t->streams);
			t->streams = NULL;
			if (dirs < 0 || files < 0)
				ptos_fault(t->bp, "cannot initialize native guest resources");
		}
		m68k_pulse_reset();
		for (int i = M68K_REG_D0; i <= M68K_REG_A7; i++)
			m68k_set_reg(i, 0);
		ptos_start_cpu(t->bp);
		while (!ptos_finished)
		{
			in_slice = 1;
			m68k_execute(PARATOS_GUEST_SLICE);
			in_slice = 0;
			if (m68k_is_halted())
				ptos_fault(m68k_get_reg(NULL, M68K_REG_PC), "guest CPU halted");
			if (pending_trap)
			{
				void (*dispatch)(void) = pending_trap;
				pending_trap = NULL;
				dispatch();
			}
			if (!ptos_finished) ptos_signal_deliver();
			reap_finished();
			if (!ptos_finished && have_peer()) ptos_task_yield();
		}
		t->status = ptos_status;
	}
	t->fault_active = 0;
}

static void process_main(void *argument)
{
	task *t = argument;
	lock_cpu(t);
	select_task(t);
	t->suspended = 0;
	run(t);
	finish(t);
	uint16_t status = t->status;
	active = NULL;
	unlock_cpu();
	ptos_call(GEMDOS_OP_PTERM, status, 0, 0, 0);
	__builtin_trap(); /* Pterm cannot return */
}

static int32_t wait_native(int16_t pid, int16_t flags, uint32_t *usage)
{
	task *t = active;
	int blocking = t && !(flags & 1) && !ptos_in_overlay();
	if (blocking) suspend();
	int32_t r = ptos_call(GEMDOS_OP_PWAITPID, pid, flags, (intptr_t)usage, 0);
	if (blocking) resume(t);
	return r == TOS_EFILNF ? TOS_ECHILD : r;
}

int32_t ptos_task_go(uint32_t bp, int take_ownership, int asynchronous)
{
	if (!active || ptos_in_overlay())
		return asynchronous ? PTOS_ENOSYS : ptos_go(bp, take_ownership);
	if (ptos_task_active_image(bp)) return TOS_EACCDN;
	if (!ptos_image_startable(bp, take_ownership)) return PTOS_EIMBA;

	unsigned slots = 1;
	for (task *child = children; child; child = child->next)
		if (!child->done) slots |= 1u << child->super_slot;
	unsigned slot = 1;
	while (slot < SUPER_SLOTS && (slots & (1u << slot))) slot++;
	if (slot == SUPER_SLOTS || lock_generation == UINT_MAX / SUPER_SLOTS) return PTOS_ENSMEM;

	task *t = calloc(1, sizeof(*t));
	if (!t) return PTOS_ENSMEM;
	t->bp = bp;
	t->lock_id = ++lock_generation * SUPER_SLOTS + slot;
	t->suspended = 1;
	for (int sig = 1; sig < GUEST_NSIG; sig++) t->signals.actions[sig] = active->signals.actions[sig];
	t->cpu = malloc(m68k_context_size());
	int32_t result = t->cpu ? ptos_task_directories(bp, &t->dirs) : PTOS_ENSMEM;
	if (result >= 0) result = ptos_clone_streams_prepare(bp, &t->streams);
	if (result >= 0)
	{
		result = ptos_call(GEMDOS_OP_MALLOC, NATIVE_STACK_BYTES, 0, 0, 0);
		if (result > 0) t->stack = result;
		else if (!result) result = PTOS_ENSMEM;
	}
	int32_t pid = 0;
	if (result >= 0)
	{
		ptos_clone_args clone = {
			.flags = PTOS_CLONE_VM | PTOS_CLONE_COPY_ALL_HANDLES | PTOS_CLONE_COPY_CWD,
			.entry = process_main, .argument = t,
			.stack_base = (void *)(uintptr_t)t->stack,
			.stack_size = NATIVE_STACK_BYTES, .child_pid = &pid
		};
		result = ptos_call(GEMDOS_OP_PCLONE, (intptr_t)&clone, sizeof(clone), 0, 0);
	}
	if (result < 0)
	{
		if (t->stack) ptos_call(GEMDOS_OP_MFREE, t->stack, 0, 0, 0);
		free(t->streams);
		free(t->cpu);
		free(t);
		/* Retain synchronous in-place GO for kernels without Pclone. */
		if (result == PTOS_ENOSYS && !asynchronous && active == root && !children)
			return ptos_go(bp, take_ownership);
		return result;
	}
	if (!result || pid <= 0 || pid > INT16_MAX)
		ptos_fault(bp, "Pclone did not return a valid PROCESS PID");
	t->pid = pid;
	__atomic_store_n(&lock_pids[slot], pid, __ATOMIC_RELEASE);
	ptos_signal_forget(pid);

	/* process_main must acquire the lock before reading the published task. */
	t->env = m68k_read_memory_32(bp + BP_ENV);
	t->super_slot = slot;
	t->synchronous = !asynchronous;
	t->retained = 1;
	t->parent = active;
	active->dependents++;
	t->next = children;
	children = t;
	ptos_drop_process(bp);
	if (take_ownership) ptos_take_image(bp);
	m68k_write_memory_32(bp + BP_PARENT, ptos_process);
	if (asynchronous) return pid;

	result = wait_native(pid, 0, NULL);
	/* The native public wait packs an eight-bit code and a signal byte.
	 * Synchronous GEMDOS Pexec returns the child's full Pterm word. */
	if (result >= 0) result = t->done && !t->native_exit ? t->status : (uint16_t)result;
	t->synchronous = 0;
	reap_finished();
	return result;
}

int32_t ptos_task_wait(int16_t pid, int16_t flags, uint32_t usage)
{
	uint32_t native_usage[2] = {0};
	if (usage) ptos_guest_buffer(usage, sizeof(native_usage));
	if ((flags & ~3) || pid == 0 || pid < -1) return PTOS_EINVAL;
	int interrupted = !(flags & 1) && ptos_signal_pending();
	int32_t result = wait_native(pid, flags | interrupted, usage ? native_usage : NULL);
	if (interrupted && !result) return TOS_EINTR;
	if (usage && result > 0)
		for (unsigned i = 0; i < 2; i++) m68k_write_memory_32(usage + 4 * i, native_usage[i]);
	return result;
}

int32_t ptos_task_fork(uint16_t fn)
{
	/* A private native snapshot copies the interpreter and the guest RAM.
	 * Shared-VM workers and in-place overlay frames need a separate design. */
	if (!active || active != root || children || ptos_in_overlay())
		return PTOS_ENOSYS;
	/* Native GEM sessions have process-owned state outside the snapshot. */
	if (ptos_vdi_has_workstations()) return PTOS_ENOSYS;
#ifdef PARATOS_NATIVE_AES
	if (ptos_aes_classic_has_clients()) return PTOS_ENOSYS;
#endif

	ptos_signal_prepare_fork();
	int32_t result = ptos_call(fn, 0, 0, 0, 0);
	if (result == 0)
	{
		/* The child resumes this same deferred trap in its private snapshot.
		 * Keep the lock held and rebind its copied owner to the new PROCESS. */
		root->pid = ptos_call(GEMDOS_OP_PGETPID, 0, 0, 0, 0);
		__atomic_store_n(&lock_pids[0], root->pid, __ATOMIC_RELEASE);
		ptos_signal_bind(&root->signals, root->pid);
		ptos_filesystem_fork_child();
	}
	return result;
}

int32_t ptos_task_exec(uint16_t mode, const char *path, char *const argv[], char *const envp[])
{
	if (active && mode == PTOS_EXEC_REPLACE && (active != root || children || ptos_in_overlay()))
		return PTOS_ENOSYS;
	task *t = active;
	int blocking = t && mode == PTOS_EXEC_LOAD_GO && !ptos_in_overlay();
	if (blocking) suspend();
	int32_t r = ptos_call(GEMDOS_OP_PEXECVE, mode, (intptr_t)path,
		(intptr_t)argv, (intptr_t)envp);
	if (blocking) resume(t);
	return r;
}

int32_t ptos_run_program(uint32_t bp)
{
	ptos_process_cleanup();
	static task initial;
	initial = (task){ .bp = bp, .retained = 1, .pid = ptos_call(GEMDOS_OP_PGETPID, 0, 0, 0, 0) };
	ptos_signal_forget(initial.pid);
	initial.cpu = malloc(m68k_context_size());
	if (!initial.cpu) return PTOS_ENSMEM;

	initial.lock_id = ++lock_generation * SUPER_SLOTS;
	__atomic_store_n(&lock_pids[0], initial.pid, __ATOMIC_RELEASE);
	lock_cpu(&initial);
	root = &initial;
	select_task(root);
	root->env = m68k_read_memory_32(bp + BP_ENV);
	m68k_init();
	m68k_set_cpu_type(M68K_CPU_TYPE_68020);
	ptos_signal_init_root();
	ptos_take_image(bp);
	run(root);
	finish(root);

	/* Keep the shared emulator alive until its last guest leaves. Kernel
	 * PROCESS lifetime and orphan reaping do not depend on this list. */
	while (children)
	{
		reap_finished();
		if (children) ptos_task_yield();
	}
	free(root->cpu);
	active = root = NULL;
	ptos_signal_bind(NULL, 0);
	ptos_use_super_state(NULL, PTOS_SUPER_STACK_END);
	ptos_process_cleanup();
	unlock_cpu();
	return initial.status;
}
