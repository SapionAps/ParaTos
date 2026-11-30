#include <stdint.h>

#include "host.h"
#include "memory.h"
#include "signals.h"
#include "tasks.h"

static guest_signals *selected;
static int32_t selected_pid;

/* Native signal handlers can run while a guest's blocking trap has dropped
 * the Musashi lock. Record only a signal bit under the kernel's own PID.
 * The selected emulator execution consumes it after reacquiring the lock. */
static uint32_t notified[INT16_MAX + 1];

static void native_handler(long signal)
{
	int32_t pid = ptos_call(GEMDOS_OP_PGETPID, 0, 0, 0, 0);
	if (pid > 0 && pid <= INT16_MAX && signal > 0 && signal < GUEST_NSIG)
		__atomic_fetch_or(&notified[pid], UINT32_C(1) << signal, __ATOMIC_RELAXED);
}

void ptos_signal_forget(int32_t pid)
{
	if (pid > 0 && pid <= INT16_MAX)
		__atomic_store_n(&notified[pid], 0, __ATOMIC_RELAXED);
}

void ptos_signal_bind(guest_signals *state, int32_t pid)
{
	selected = state;
	selected_pid = pid;
}

static int32_t native_install(int signal, const guest_signal_action *action)
{
	struct {
		uint32_t handler, mask;
		uint16_t flags;
	} __attribute__((packed)) wire = {
		action->handler > 1 ? (uint32_t)(uintptr_t)native_handler : action->handler,
		action->mask,
		action->flags & GUEST_SA_NOCLDSTOP
	};
	return ptos_task_io(GEMDOS_OP_PSIGACTION, signal, (intptr_t)&wire, 0, NULL);
}

static int32_t native_mask(uint32_t value)
{
	if (value == UINT32_MAX) return ptos_call(GEMDOS_OP_PSIGBLOCK, 0, 0, 0, 0);
	return ptos_task_io(GEMDOS_OP_PSIGSETMASK, value, 0, 0, NULL);
}

static const guest_signal_ops operations = { ptos_guest_range, native_install, native_mask };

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

void ptos_signal_deliver(void)
{
	if (!selected || selected_pid <= 0 || selected_pid > INT16_MAX) return;
	uint32_t *pending = &notified[selected_pid];
	uint32_t bits = __atomic_load_n(pending, __ATOMIC_RELAXED);
	if (!bits) return;
	int signal = __builtin_ctz(bits);
	__atomic_fetch_and(pending, ~(UINT32_C(1) << signal), __ATOMIC_RELAXED);
	if (guest_signal_deliver(selected, &operations, signal) < 0)
		ptos_fault(0, "cannot enter guest signal handler");
}

int32_t ptos_signal_call(uint16_t fn, int32_t a, uint32_t b, uint32_t c)
{
	if (!selected || ptos_in_overlay()) return PTOS_ENOSYS;
	switch (fn)
	{
	case GEMDOS_OP_PSIGNAL:
		return guest_signal_set(selected, &operations, a, b);
	case GEMDOS_OP_PSIGACTION:
		/* Even a query must report an unsupported native signal backend. */
		if (!b && ptos_call(GEMDOS_OP_PSIGBLOCK, 0, 0, 0, 0) == PTOS_ENOSYS)
			return PTOS_ENOSYS;
		return guest_signal_action_call(selected, &operations, a, b, c);
	case GEMDOS_OP_PSIGRETURN:
		return guest_signal_return(selected, &operations);
	case GEMDOS_OP_PAUSE: case GEMDOS_OP_PSIGPAUSE:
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
