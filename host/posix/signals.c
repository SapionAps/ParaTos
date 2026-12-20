#include <errno.h>
#include <pthread.h>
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
static _Atomic unsigned int child_exit_hint;
static _Atomic unsigned int caught_sigchld;
static volatile sig_atomic_t poll_wakeup = -1;

int PosixSignalStageExitNumber(void)
{
#ifdef __APPLE__
	return SIGINFO;
#else
	return SIGRTMIN;
#endif
}

int PosixSignalIoInterruptNumber(void)
{
#ifdef __APPLE__
	return SIGEMT;
#else
	return SIGRTMIN + 1;
#endif
}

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

static void wake_signal_wait(void)
{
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

static void notify(int native)
{
	int signal = PosixSignalNumber(native);
	if (!signal) return;
	atomic_fetch_or_explicit(&pending, bit(signal), memory_order_relaxed);
	wake_signal_wait();
}

static void stage_exit_hint(int native)
{
	(void)native;
	atomic_store_explicit(&child_exit_hint, 1, memory_order_relaxed);
	if (atomic_load_explicit(&caught_sigchld, memory_order_relaxed)) wake_signal_wait();
}

static void child_exit_notice(int native, siginfo_t *info, void *context)
{
	(void)context;
	/* A kernel child event is a hint to inspect owned completion records.
	 * Explicitly sent SIGCHLD remains a normal guest signal. */
	if (info->si_code == CLD_EXITED || info->si_code == CLD_KILLED ||
		info->si_code == CLD_DUMPED || info->si_code == CLD_STOPPED ||
		info->si_code == CLD_TRAPPED || info->si_code == CLD_CONTINUED)
		stage_exit_hint(native);
	else notify(native);
}

void PosixSignalStageExit(pid_t parent)
{
	if (parent == getppid()) kill(parent, PosixSignalStageExitNumber());
}

void PosixSignalChildComplete(void)
{
	if (state.actions[GUEST_SIGCHLD].handler > 1)
		atomic_fetch_or_explicit(&pending, bit(GUEST_SIGCHLD), memory_order_relaxed);
}

static void observe_child_exits(void)
{
	if (!atomic_exchange_explicit(&child_exit_hint, 0, memory_order_relaxed)) return;
	int saved = errno;
	int complete = PosixObserveStageExits();
	complete |= PosixObserveNativeExits();
	if (complete) PosixSignalChildComplete();
	errno = saved;
}

static void discard_signal(int native) { (void)native; }

void PosixSignalPollWake(int fd)
{
	poll_wakeup = fd;
}

int PosixSignalInit(void)
{
	/* This host-only signal wakes the parent at staged guest exit, which
	 * can precede the host supervisor's SIGCHLD by an arbitrary interval. */
	struct sigaction stage = {0};
	stage.sa_handler = stage_exit_hint;
	stage.sa_flags = SA_RESTART;
	sigemptyset(&stage.sa_mask);
	if (sigaction(PosixSignalStageExitNumber(), &stage, NULL) < 0) return -1;
	struct sigaction interrupt = {0};
	interrupt.sa_handler = discard_signal;
	sigemptyset(&interrupt.sa_mask);
	if (sigaction(PosixSignalIoInterruptNumber(), &interrupt, NULL) < 0) return -1;
	sigset_t wake;
	sigemptyset(&wake);
	sigaddset(&wake, PosixSignalStageExitNumber());
	sigaddset(&wake, PosixSignalIoInterruptNumber());
	if (sigprocmask(SIG_UNBLOCK, &wake, NULL) < 0) return -1;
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

static int ignored_in_guest(int signal)
{
	uint32_t handler = state.actions[signal].handler;
	return handler == 1 || (signal == GUEST_SIGCHLD && handler == 0);
}

static int32_t install(int signal, const guest_signal_action *action)
{
	int native = native_signals[signal];
	/* These host signals still belong to the emulator's memory-fault handler. */
	if (!native || native == SIGSEGV || native == SIGBUS) return TOS_ENOSYS;
	sigset_t set, previous;
	mask_to_sigset(&set, bit(signal));
	/* The host uses a discard handler for virtual SIG_IGN on these
	 * signals. Drain any blocked instances under the old disposition
	 * before installing a guest handler and unblocking the signal. */
	int drain_ignored = action->handler > 1 && ignored_in_guest(signal) &&
		(signal == GUEST_SIGPIPE || signal == GUEST_SIGCHLD);
	if (drain_ignored && sigprocmask(SIG_UNBLOCK, &set, &previous) < 0) return MapErrno();
	struct sigaction host_action = {0};
	sigemptyset(&host_action.sa_mask);
	if (action->handler > 1)
	{
		if (signal == GUEST_SIGCHLD)
		{
			if (state.actions[signal].handler <= 1)
			{
				PosixObserveStageExits();
				PosixObserveNativeExits();
			}
			host_action.sa_sigaction = child_exit_notice;
			host_action.sa_flags |= SA_SIGINFO | SA_RESTART;
		}
		else host_action.sa_handler = notify;
	}
	else if (signal == GUEST_SIGPIPE || (signal == GUEST_SIGCHLD && action->handler == 1))
	{
		host_action.sa_handler = discard_signal;
		host_action.sa_flags |= SA_RESTART;
	}
	else host_action.sa_handler = action->handler ? SIG_IGN : SIG_DFL;
	if (action->flags & GUEST_SA_NOCLDSTOP) host_action.sa_flags |= SA_NOCLDSTOP;
	if (sigaction(native, &host_action, NULL) < 0)
	{
		int error = errno;
		if (drain_ignored) sigprocmask(SIG_SETMASK, &previous, NULL);
		errno = error;
		return MapErrno();
	}
	if (action->handler <= 1) atomic_fetch_and_explicit(&pending, ~bit(signal), memory_order_relaxed);
	if (signal == GUEST_SIGCHLD)
		atomic_store_explicit(&caught_sigchld, action->handler > 1, memory_order_relaxed);
	if (!drain_ignored && sigprocmask(SIG_UNBLOCK, &set, NULL) < 0) return MapErrno();
	return 0;
}

static int32_t set_mask(uint32_t value)
{
	sigset_t set, old;
	mask_to_sigset(&set, value);
	int error = pthread_sigmask(SIG_SETMASK, value == UINT32_MAX ? NULL : &set, &old);
	if (error) { errno = error; return MapErrno(); }
	return sigset_to_mask(&old);
}

static const guest_signal_ops operations = { range, install, set_mask };

int PosixSignalPending(void)
{
	observe_child_exits();
	int saved = errno;
	uint32_t mask = set_mask(UINT32_MAX);
	errno = saved;
	return (atomic_load_explicit(&pending, memory_order_relaxed) & ~mask) != 0;
}

int PosixSignalInterruptible(void)
{
#ifdef PARATOS_IO_TEST
	return 1;
#else
	uint32_t mask = set_mask(UINT32_MAX);
	for (int sig = 1; sig < GUEST_NSIG; sig++)
		if (state.actions[sig].handler > 1 && !(mask & bit(sig))) return 1;
	return 0;
#endif
}

static void deliver(uint32_t mask)
{
	observe_child_exits();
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
	atomic_store_explicit(&child_exit_hint, 0, memory_order_relaxed);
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

void PosixSignalHostExec(const char *path, char *const argv[], char *const envp[], int replacing)
{
	/* The runtime catches these host signals to preserve pipe errors and
	 * wait ownership. The new image must inherit the guest's SIG_IGN. */
	struct sigaction ignore = {0}, pipe, child;
	ignore.sa_handler = SIG_IGN;
	sigemptyset(&ignore.sa_mask);
	int restore_pipe = state.actions[GUEST_SIGPIPE].handler == 1;
	int restore_child = state.actions[GUEST_SIGCHLD].handler == 1;
	if (replacing && restore_child && PosixHasNativeChildren())
	{
		/* SIG_IGN can cause auto-reaping before exec succeeds. The
		 * current guest must still own its child statuses on error. */
		errno = ENOSYS;
		return;
	}
	if (restore_pipe && sigaction(SIGPIPE, &ignore, &pipe) < 0) return;
	if (!restore_child || sigaction(SIGCHLD, &ignore, &child) == 0)
		execve(path, argv, envp);
	else restore_child = 0;
	int saved = errno;
	if (restore_child) sigaction(SIGCHLD, &child, NULL);
	if (restore_pipe) sigaction(SIGPIPE, &pipe, NULL);
	errno = saved;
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
	observe_child_exits();
	sigset_t set;
	if (sigpending(&set) < 0) return MapErrno();
	uint32_t bits = sigset_to_mask(&set) | atomic_load_explicit(&pending, memory_order_relaxed);
	for (int sig = 1; sig < GUEST_NSIG; sig++)
		if (ignored_in_guest(sig)) bits &= ~bit(sig);
	return bits & (uint32_t)set_mask(UINT32_MAX);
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
	observe_child_exits();
	if (!(atomic_load_explicit(&pending, memory_order_relaxed) & ~mask))
	{
		PosixPause();
		while (!(atomic_load_explicit(&pending, memory_order_relaxed) & ~mask))
		{
			if (sigsuspend(&temporary) < 0 && errno != EINTR)
			{
				result = MapErrno();
				break;
			}
			observe_child_exits();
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
