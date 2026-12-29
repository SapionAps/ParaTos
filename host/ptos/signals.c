#include <stdint.h>

#include "host.h"
#include "memory.h"
#include "signals.h"
#include "tasks.h"

static guest_signals *selected;
static int32_t selected_pid;
static int native_available;

typedef struct native_action {
	uint32_t handler, mask;
	uint16_t flags;
} __attribute__((packed)) native_action;

/* Native signal handlers can run while a guest's blocking trap has dropped
 * the Musashi lock. Record only a signal bit under the kernel's own PID.
 * The selected emulator execution consumes it after reacquiring the lock. */
static uint32_t notified[INT16_MAX + 1];

static uint32_t *signal_slot(int32_t pid)
{
	return pid > 0 && pid <= INT16_MAX ? &notified[pid] : NULL;
}

static uint32_t pending_signals(void)
{
	uint32_t *slot = signal_slot(selected_pid);
	return slot ? __atomic_load_n(slot, __ATOMIC_RELAXED) : 0;
}

void ptos_signal_post(int32_t pid, long signal)
{
	uint32_t *slot = signal_slot(pid);
	if (slot && signal > 0 && signal < GUEST_NSIG)
		__atomic_fetch_or(slot, UINT32_C(1) << signal, __ATOMIC_RELAXED);
}

static void native_handler(long signal)
{
	ptos_signal_post(ptos_call(GEMDOS_OP_PGETPID, 0, 0, 0, 0), signal);
}

void ptos_signal_forget(int32_t pid)
{
	uint32_t *slot = signal_slot(pid);
	if (slot) __atomic_store_n(slot, 0, __ATOMIC_RELAXED);
}

void ptos_signal_prepare_fork(void)
{
	/* Only the standalone root can fork. Every other slot belongs to a
	 * retired worker. Drop those bits before the COW snapshot so a reused
	 * PID starts clean and a callback at the child's fork return is kept. */
	for (int32_t pid = 1; pid <= INT16_MAX; pid++)
		if (pid != selected_pid && __atomic_load_n(&notified[pid], __ATOMIC_RELAXED))
			ptos_signal_forget(pid);
}

void ptos_signal_bind(guest_signals *state, int32_t pid)
{
	selected = state;
	selected_pid = pid;
}

static int32_t native_install(int signal, const guest_signal_action *action)
{
	native_action wire = {
		action->handler > 1 ? (uint32_t)(uintptr_t)native_handler : action->handler,
		action->mask,
		action->flags & GUEST_SA_NOCLDSTOP
	};
	int32_t result = ptos_task_io(GEMDOS_OP_PSIGACTION, signal, (intptr_t)&wire, 0, NULL);
	uint32_t *slot = signal_slot(selected_pid);
	if (!result && slot && action->handler <= 1)
		__atomic_fetch_and(slot, ~(UINT32_C(1) << signal), __ATOMIC_RELAXED);
	return result;
}

void ptos_signal_init_root(void)
{
	native_available = ptos_call(GEMDOS_OP_PSIGBLOCK, 0, 0, 0, 0) != PTOS_ENOSYS;
	if (!native_available) return;
	for (int signal = 1; signal < GUEST_NSIG; signal++)
	{
		native_action action;
		if (ptos_call(GEMDOS_OP_PSIGACTION, signal, 0, (intptr_t)&action, 0) == 0 && action.handler == 1)
			selected->actions[signal] = (guest_signal_action){ action.handler, action.mask, action.flags };
	}
}

static int32_t native_mask(uint32_t value)
{
	if (value == UINT32_MAX) return ptos_call(GEMDOS_OP_PSIGBLOCK, 0, 0, 0, 0);
	return ptos_task_io(GEMDOS_OP_PSIGSETMASK, value, 0, 0, NULL);
}

static const guest_signal_ops operations = { ptos_guest_range, native_install, native_mask };

int ptos_signal_pending(void)
{
	if (!native_available || ptos_in_overlay() || !pending_signals()) return 0;
	uint32_t mask = native_mask(UINT32_MAX);
	return (pending_signals() & ~mask) != 0;
}

void ptos_signal_reset_child(void)
{
	uint32_t mask = 0;
	int restore = 0;
	for (int sig = 1; sig < GUEST_NSIG; sig++)
	{
		if (selected->actions[sig].handler <= 1) continue;
		if (!restore) { mask = native_mask(UINT32_MAX); restore = 1; }
		selected->actions[sig] = (guest_signal_action){0};
		native_install(sig, &selected->actions[sig]);
	}
	if (restore) native_mask(mask);
}

void ptos_signal_deliver_mask(uint32_t mask)
{
	if (!selected) return;
	uint32_t bits = pending_signals() & ~mask;
	if (!bits) return;
	int signal = __builtin_ctz(bits);
	__atomic_fetch_and(signal_slot(selected_pid), ~(UINT32_C(1) << signal), __ATOMIC_RELAXED);
	if (guest_signal_deliver(selected, &operations, signal, mask) < 0)
		ptos_fault(0, "cannot enter guest signal handler");
}

void ptos_signal_deliver(void)
{
	/* The kernel posts caught signals at syscall returns. A guest that
	 * only computes still needs one outside Musashi and the CPU lock. */
	if (native_available)
		ptos_signal_deliver_mask(ptos_task_io(GEMDOS_OP_PSIGBLOCK, 0, 0, 0, NULL));
}

void ptos_signal_trap_complete(void)
{
	/* A native syscall in this trap may already have consumed the kernel
	 * signal. Service the emulator notification before the next guest trap. */
	if (pending_signals() && !ptos_in_overlay()) ptos_defer_trap(NULL);
}

int32_t ptos_signal_call(uint16_t fn, int32_t a, uint32_t b, uint32_t c)
{
	if (!selected || !native_available || ptos_in_overlay()) return PTOS_ENOSYS;
	switch (fn)
	{
	case GEMDOS_OP_PSIGNAL:
		return guest_signal_set(selected, &operations, a, b);
	case GEMDOS_OP_PSIGACTION:
		return guest_signal_action_call(selected, &operations, a, b, c);
	case GEMDOS_OP_PSIGRETURN:
		return guest_signal_return(selected, &operations);
	case GEMDOS_OP_PAUSE: case GEMDOS_OP_PSIGPAUSE: {
		uint32_t mask = fn == GEMDOS_OP_PAUSE ? (uint32_t)native_mask(UINT32_MAX) : (uint32_t)a;
		/* The native callback may have already consumed the kernel's
		 * pending bit at a preceding syscall in the same emulation slice. */
		if (pending_signals() & ~mask) return 0;
		return ptos_task_io(fn, a, 0, 0, NULL);
	}
	case GEMDOS_OP_PSIGPENDING: {
		int32_t pending = ptos_call(fn, 0, 0, 0, 0);
		if (!pending_signals()) return pending;
		return (uint32_t)pending | (pending_signals() & (uint32_t)native_mask(UINT32_MAX));
	}
	case GEMDOS_OP_PSIGSETMASK: case GEMDOS_OP_PSIGBLOCK:
		return ptos_task_io(fn, a, 0, 0, NULL);
	case GEMDOS_OP_PKILL:
		/* A different owned guest cannot hold Musashi while we dispatch.
		 * Release our own lock before a potentially fatal self-signal. */
		return !a || a == selected_pid || a == -selected_pid
			? ptos_task_io(fn, a, (int16_t)b, 0, NULL)
			: ptos_call(fn, a, (int16_t)b, 0, 0);
	default:
		return ptos_call(fn, 0, 0, 0, 0);
	}
}
