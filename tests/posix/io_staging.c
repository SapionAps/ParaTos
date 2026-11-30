#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include "tasks.h"
#include "gemdos.h"
#include "signals.h"

uint8_t *memory;
size_t memory_sz;
static int reads, writes, signal_waits;
static int interrupt_io, notify_before_poll;
void PosixTestNotifySignal(int signal);
ssize_t __real_write(int fd, const void *buffer, size_t count);
int __real_poll(struct pollfd *fds, nfds_t count, int timeout);
int32_t MapErrno(void) { assert(errno == EINTR); return TOS_ERROR; }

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

ssize_t __wrap_read(int fd, void *buffer, size_t count)
{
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
	if (fd >= 3) return __real_write(fd, buffer, count); /* transient poll wake pipe */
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
	memory_sz = 16;
	memory = calloc(1, 64);
	assert(memory);
	PosixResume();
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
	assert(Psigpause(1 << 13) == 0);
	assert(signal_waits == 4);
	PosixSignalFork();
	notify_before_poll = 1;
	assert(PosixPoll(NULL, 0, -1) == -1 && errno == EINTR && !notify_before_poll);
	PosixSignalFork();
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
