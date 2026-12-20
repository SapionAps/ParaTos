#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <stdatomic.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/socket.h>
#include <time.h>
#include "tasks.h"
#include "gemdos.h"
#include "signals.h"

uint8_t *memory;
size_t memory_sz;
static int opens, reads, writes, signal_waits;
static int interrupt_io, notify_before_poll, interrupt_poll;
static _Atomic int notify_before_transfer = -1;
void PosixTestNotifySignal(int signal);
ssize_t __real_read(int fd, void *buffer, size_t count);
ssize_t __real_write(int fd, const void *buffer, size_t count);
int __real_poll(struct pollfd *fds, nfds_t count, int timeout);
int32_t MapErrno(void) { assert(errno == EINTR); return TOS_ERROR; }
int PosixObserveNativeExits(void) { return 0; }

char *read_path(emuptr32_t address)
{
	assert(address == 1);
	return strdup("CHANNEL");
}

int __wrap_open(const char *path, int flags, ...)
{
	assert(!strcmp(path, "CHANNEL") && flags == O_RDONLY);
	PosixResume(); /* The FIFO peer must be able to acquire the execution lock. */
	PosixPause();
	if (++opens == 1)
	{
		/* Model a child exit arriving while the reader returns from the
		 * FIFO rendezvous. An unmasked host hint can interrupt that open. */
		sigset_t queued;
		assert(raise(SIGRTMIN) == 0);
		assert(sigpending(&queued) == 0);
		if (!sigismember(&queued, SIGRTMIN))
		{
			errno = EINTR;
			return -1;
		}
	}
	return dup(STDIN_FILENO);
}

int __wrap_sigsuspend(const sigset_t *mask)
{
	assert(sigismember(mask, SIGPIPE) == (signal_waits >= 2));
	PosixResume(); /* A peer must be able to run while this guest is waiting. */
	/* The first wake only models the host's internal SIGCHLD handler. */
	if (signal_waits++ % 2) PosixTestNotifySignal(SIGUSR1);
	PosixPause();
	errno = EINTR;
	return -1;
}

int __wrap_poll(struct pollfd *fds, nfds_t count, int timeout)
{
	if (interrupt_poll)
	{
		interrupt_poll = 0;
		errno = EINTR;
		return -1;
	}
	if (notify_before_poll)
	{
		notify_before_poll = 0;
		PosixTestNotifySignal(SIGUSR1);
	}
	return __real_poll(fds, count, timeout);
}

static int interrupt_wait(void)
{
	if (interrupt_io <= 0) return 0;
	interrupt_io = -1;
	PosixTestNotifySignal(SIGUSR1);
	errno = EINTR;
	return 1;
}

static void notify_transfer(int fd)
{
	if (atomic_compare_exchange_strong(&notify_before_transfer, &fd, -1))
	{
		assert(!(fcntl(fd, F_GETFL) & O_NONBLOCK));
		PosixTestNotifySignal(SIGUSR1);
		/* An early kick can run before the actual descriptor transfer. */
		const struct timespec delay = {0, 10000000};
		nanosleep(&delay, NULL);
	}
}

ssize_t __wrap_read(int fd, void *buffer, size_t count)
{
	if (fd >= 3) { notify_transfer(fd); return __real_read(fd, buffer, count); }
	assert(fd == 0 && count == 4 && buffer != memory);
	assert(interrupt_io >= 0);
	if (interrupt_wait()) return -1;
	/* Simulate a second guest acquiring the execution lock while I/O runs. */
	PosixResume();
	memset(memory, 'B', count);
	memset(buffer, 'Z', count);
	PosixPause();
	reads++;
	return (ssize_t)count;
}

ssize_t __wrap_write(int fd, const void *buffer, size_t count)
{
	if (fd >= 3) { notify_transfer(fd); return __real_write(fd, buffer, count); }
	assert(fd == 1 && count == 4 && buffer != memory);
	assert(interrupt_io >= 0);
	if (interrupt_wait()) return -1;
	PosixResume();
	memset(memory, 'B', count);
	assert(!memcmp(buffer, "AAAA", count));
	PosixPause();
	writes++;
	return (ssize_t)count;
}

int main(void)
{
	/* The mocked regular-file transfers must run even when the test
	 * harness supplies anonymous pipes for standard input/output. */
	FILE *stub = tmpfile();
	assert(stub && dup2(fileno(stub), 0) == 0 && dup2(fileno(stub), 1) == 1);
	if (fileno(stub) > 1) fclose(stub);
	assert(PosixSignalInit() == 0);
	memory_sz = 16;
	memory = calloc(1, 64);
	assert(memory);
	PosixResume();
	int fifo = Fopen(1, 0);
	assert(fifo >= 3 && opens == 1);
	assert(close(fifo) == 0);
	sigset_t mask;
	assert(sigprocmask(SIG_SETMASK, NULL, &mask) == 0);
	assert(!sigismember(&mask, SIGRTMIN));
	PosixSignalFork();
	memset(memory, 'A', 4);
	assert(PosixWrite(1, memory, 4) == 4);
	assert(writes == 1 && !memcmp(memory, "BBBB", 4));
	assert(PosixRead(0, memory, 4) == 4);
	assert(reads == 1 && !memcmp(memory, "ZZZZ", 4));
	/* A host-owned buffer may be near the guest mapping in virtual address
	 * space. Generic I/O must not infer buffer ownership from its address. */
	memcpy(memory + 32, "AAAA", 4);
	assert(PosixWrite(1, memory + 32, 4) == 4);
	assert(PosixRead(0, memory + 32, 4) == 4);
	assert(!memcmp(memory + 32, "ZZZZ", 4));
	assert(Fread(0, 4, 15) == TOS_EINVAL);
	assert(Fwrite(1, 4, 15) == TOS_EINVAL);
	assert(reads == 2 && writes == 2);
	errno = ERANGE;
	PosixLog(1, "%s", "AAAA");
	assert(errno == ERANGE);
	assert(writes == 3); /* host diagnostics also let a peer acquire the lock */
	Pause();
	PosixSignalFork();
	interrupt_poll = 1;
	assert(PosixPoll(NULL, 0, 5) == 0 && !interrupt_poll);
	assert(Psigpause(1 << 13) == 0);
	assert(signal_waits == 4);
	PosixSignalFork();
	notify_before_poll = 1;
	assert(PosixPoll(NULL, 0, -1) == -1 && errno == EINTR && !notify_before_poll);
	PosixSignalFork();
	int reused[2];
	assert(pipe(reused) == 0);
	close(reused[0]);
	close(reused[1]);
	struct pollfd unbound = { .fd = reused[0], .events = POLLIN };
	assert(PosixPoll(&unbound, 1, 50) == 1 && unbound.revents == POLLNVAL);
	int guest_pipe[2];
	assert(pipe(guest_pipe) == 0);
	/* The runtime must interrupt real empty and full pipes even if the
	 * signal arrives before the transfer syscall enters the kernel. */
	alarm(5);
	notify_before_transfer = guest_pipe[0];
	assert(PosixRead(guest_pipe[0], memory, 4) == -1 && errno == EINTR && notify_before_transfer == -1);
	assert(!(fcntl(guest_pipe[0], F_GETFL) & O_NONBLOCK));
	PosixSignalFork();
	assert(fcntl(guest_pipe[1], F_SETFL, O_NONBLOCK) == 0);
	while (__real_write(guest_pipe[1], "x", 1) == 1) {}
	assert(errno == EAGAIN || errno == EWOULDBLOCK);
	assert(fcntl(guest_pipe[1], F_SETFL, 0) == 0);
	notify_before_transfer = guest_pipe[1];
	assert(PosixWrite(guest_pipe[1], memory, 4) == -1 && errno == EINTR && notify_before_transfer == -1);
	assert(!(fcntl(guest_pipe[1], F_GETFL) & O_NONBLOCK));
	PosixSignalFork();
	alarm(0);
	close(guest_pipe[0]);
	close(guest_pipe[1]);
	int stream[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM, 0, stream) == 0);
	notify_before_transfer = stream[0];
	assert(PosixRead(stream[0], memory, 4) == -1 && errno == EINTR && notify_before_transfer == -1);
	assert(!(fcntl(stream[0], F_GETFL) & O_NONBLOCK));
	PosixSignalFork();
	close(stream[0]);
	close(stream[1]);
	interrupt_io = 1;
	assert(PosixRead(0, memory, 4) == -1 && errno == EINTR && interrupt_io == -1);
	PosixSignalFork();
	interrupt_io = 1;
	assert(PosixWrite(1, memory, 4) == -1 && errno == EINTR && interrupt_io == -1);
	PosixSignalFork();
	interrupt_io = 0;
	PosixPause();
	PosixLog(1, "%s", "AAAA"); /* startup diagnostics have no execution lock */
	assert(writes == 4);
	free(memory);
	return 0;
}
