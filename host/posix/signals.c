#include <errno.h>
#include <signal.h>
#include <stdatomic.h>
#include <unistd.h>

#include "common.h"
#include "gemdos.h"
#include "host.h"
#include "guest_memory.h"
#include "signals.h"
#include "tasks.h"
#include "../../guest_signals.h"

static const int native_signals[GUEST_NSIG] = {
	0, SIGHUP, SIGINT, SIGQUIT, SIGILL, SIGTRAP, SIGABRT, 0,
	SIGFPE, SIGKILL, SIGBUS, SIGSEGV, SIGSYS, SIGPIPE, SIGALRM, SIGTERM,
	SIGURG, SIGSTOP, SIGTSTP, SIGCONT, SIGCHLD, SIGTTIN, SIGTTOU, SIGIO,
	SIGXCPU, SIGXFSZ, SIGVTALRM, SIGPROF, SIGWINCH, SIGUSR1, SIGUSR2,
#ifdef SIGPWR
	SIGPWR
#endif
};

static guest_signals state;
/* The host handler cannot touch Musashi, guest memory or the family lock. */
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "signal notification must be lock-free");
static _Atomic unsigned int pending;
static volatile sig_atomic_t poll_wakeup = -1;

static uint32_t bit(int signal)
{
	return UINT32_C(1) << signal;
}

int PosixSignalNumber(int native)
{
	if (native)
		for (int sig = 1; sig < GUEST_NSIG; sig++)
			if (native_signals[sig] == native) return sig;
	return 0;
}

static void mask_to_sigset(sigset_t *set, uint32_t mask)
{
	sigemptyset(set);
	for (int sig = 1; sig < GUEST_NSIG; sig++)
		if ((mask & bit(sig)) && native_signals[sig]) sigaddset(set, native_signals[sig]);
}

static uint32_t sigset_to_mask(const sigset_t *set)
{
	uint32_t mask = 0;
	for (int sig = 1; sig < GUEST_NSIG; sig++)
		if (native_signals[sig] && sigismember(set, native_signals[sig]) == 1) mask |= bit(sig);
	return mask;
}

static int range(uint32_t address, uint32_t length)
{
	return address >= POSIX_HEAP_START && length <= POSIX_RAM_BYTES && address <= POSIX_RAM_BYTES - length;
}

static void notify(int native)
{
	int signal = PosixSignalNumber(native);
	if (!signal) return;
	atomic_fetch_or_explicit(&pending, bit(signal), memory_order_relaxed);
	int fd = poll_wakeup;
	if (fd >= 0)
	{
		int saved = errno;
		const char wake = 0;
		ssize_t result;
		do { result = write(fd, &wake, 1); } while (result < 0 && errno == EINTR);
		errno = saved;
	}
}

static void discard_signal(int native) { (void)native; }

void PosixSignalPollWake(int fd)
{
	poll_wakeup = fd;
}

int PosixSignalInit(void)
{
	for (int sig = 1; sig < GUEST_NSIG; sig++)
	{
		int native = native_signals[sig];
		if (!native || native == SIGSTOP || native == SIGKILL) continue;
		struct sigaction inherited;
		if (sigaction(native, NULL, &inherited) < 0) return -1;
		if (inherited.sa_handler != SIG_IGN) continue;
		state.actions[sig].handler = 1;
		if (sig == GUEST_SIGCHLD)
		{
			/* Auto-reaping would consume the runtime's owned child statuses. */
			struct sigaction retained = {0};
			retained.sa_handler = discard_signal;
			sigemptyset(&retained.sa_mask);
			if (sigaction(native, &retained, NULL) < 0) return -1;
		}
	}
	return 0;
}

#ifdef PARATOS_IO_TEST
void PosixTestNotifySignal(int signal) { notify(signal); }
#endif

static int32_t install(int signal, const guest_signal_action *action)
{
	int native = native_signals[signal];
	/* These host signals still belong to the emulator's memory-fault handler. */
	if (!native || native == SIGSEGV || native == SIGBUS) return TOS_ENOSYS;
	struct sigaction host_action = {0};
	sigemptyset(&host_action.sa_mask);
	if (action->handler > 1) host_action.sa_handler = notify;
	else if (signal == GUEST_SIGPIPE || (signal == GUEST_SIGCHLD && action->handler == 1))
		host_action.sa_handler = discard_signal;
	else host_action.sa_handler = action->handler ? SIG_IGN : SIG_DFL;
	if (action->flags & GUEST_SA_NOCLDSTOP) host_action.sa_flags |= SA_NOCLDSTOP;
	if (sigaction(native, &host_action, NULL) < 0) return MapErrno();
	if (action->handler <= 1) atomic_fetch_and_explicit(&pending, ~bit(signal), memory_order_relaxed);
	sigset_t set;
	mask_to_sigset(&set, bit(signal));
	if (sigprocmask(SIG_UNBLOCK, &set, NULL) < 0) return MapErrno();
	return 0;
}

static int32_t set_mask(uint32_t value)
{
	sigset_t set, old;
	mask_to_sigset(&set, value);
	if (sigprocmask(SIG_SETMASK, value == UINT32_MAX ? NULL : &set, &old) < 0) return MapErrno();
	return sigset_to_mask(&old);
}

static const guest_signal_ops operations = { range, install, set_mask };

int PosixSignalPending(void)
{
	int saved = errno;
	uint32_t mask = set_mask(UINT32_MAX);
	errno = saved;
	return (atomic_load_explicit(&pending, memory_order_relaxed) & ~mask) != 0;
}

static void deliver(uint32_t mask)
{
	uint32_t bits = atomic_load_explicit(&pending, memory_order_relaxed) & ~mask;
	if (!bits) return;
	int signal = __builtin_ctz(bits);
	atomic_fetch_and_explicit(&pending, ~bit(signal), memory_order_relaxed);
	if (guest_signal_deliver(&state, &operations, signal, mask) < 0) PosixTerminate(255);
}

void PosixSignalDeliver(void)
{
	deliver(set_mask(UINT32_MAX));
}

int PosixSignalReturn(void)
{
	return guest_signal_return(&state, &operations);
}

void PosixSignalFork(void)
{
	atomic_store_explicit(&pending, 0, memory_order_relaxed);
}

void PosixSignalExec(void)
{
	uint32_t mask = set_mask(UINT32_MAX);
	guest_signal_discard(&state);
	for (int sig = 1; sig < GUEST_NSIG; sig++)
		if (state.actions[sig].handler > 1)
		{
			state.actions[sig] = (guest_signal_action){0};
			install(sig, &state.actions[sig]);
		}
	set_mask(mask);
	PosixSignalFork();
}

void PosixSignalCleanup(void)
{
	guest_signal_discard(&state);
}

int16_t Pkill(int16_t pid, int16_t signal)
{
	if (signal < 0 || signal >= GUEST_NSIG) return TOS_EBADARG;
	if (signal && (!native_signals[signal] || native_signals[signal] == SIGSEGV ||
		native_signals[signal] == SIGBUS || (signal >= 17 && signal <= 19) ||
		signal == 21 || signal == 22)) return TOS_ENOSYS;
	int target = pid < 0 ? -(int)pid : pid;
	if (target > INT16_MAX) return TOS_EFILNF;
	pid_t native = !pid || pid == PosixTaskPid() || target == PosixTaskPid()
		? getpid() : PosixStageHostPid(target);
	if (!native) native = PosixChildHostPid(target);
	if (!native) return TOS_EFILNF;
	return kill(native, native_signals[signal]) < 0 ? MapErrno() : 0;
}

int32_t Psigblock(int32_t mask)
{
	sigset_t set, old;
	mask_to_sigset(&set, mask);
	if (sigprocmask(SIG_BLOCK, &set, &old) < 0) return MapErrno();
	return sigset_to_mask(&old);
}

int32_t Psigsetmask(int32_t mask)
{
	sigset_t set, old;
	mask_to_sigset(&set, mask);
	if (sigprocmask(SIG_SETMASK, &set, &old) < 0) return MapErrno();
	return sigset_to_mask(&old);
}

int32_t Psigpending(void)
{
	sigset_t set;
	if (sigpending(&set) < 0) return MapErrno();
	return (sigset_to_mask(&set) | atomic_load_explicit(&pending, memory_order_relaxed)) &
		(uint32_t)set_mask(UINT32_MAX);
}

static int32_t suspend_signals(uint32_t mask, int replace)
{
	sigset_t all, old, temporary;
	sigfillset(&all);
	if (sigprocmask(SIG_BLOCK, &all, &old) < 0) return MapErrno();
	if (replace) mask_to_sigset(&temporary, mask);
	else
	{
		temporary = old;
		mask = sigset_to_mask(&old);
	}
	int result = 0;
	if (!(atomic_load_explicit(&pending, memory_order_relaxed) & ~mask))
	{
		PosixPause();
		while (!(atomic_load_explicit(&pending, memory_order_relaxed) & ~mask))
			if (sigsuspend(&temporary) < 0 && errno != EINTR)
			{
				result = MapErrno();
				break;
			}
		PosixResume();
	}
	sigprocmask(SIG_SETMASK, &old, NULL);
	/* A notification selected with the temporary mask still has to enter
	 * the guest handler when the original mask blocks that same signal. */
	return result;
}

int32_t Psigpause(int32_t mask)
{
	return suspend_signals(mask, 1);
}

int32_t Pause(void)
{
	return suspend_signals(0, 0);
}

void PosixSignalDeliverAfterPause(int32_t mask)
{
	deliver(mask);
}

int32_t Psignal(int16_t signal, int32_t handler)
{
	return guest_signal_set(&state, &operations, signal, (uint32_t)handler);
}

int32_t Psigaction(int16_t signal, emuptr32_t input, emuptr32_t output)
{
	return guest_signal_action_call(&state, &operations, signal, input, output);
}

int32_t Psigintr(int16_t vec, int16_t signal)
{
	(void)vec;
	(void)signal;
	return TOS_ENOSYS;
}
