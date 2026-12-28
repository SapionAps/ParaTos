#pragma once
#include <mint/osbind.h>
#include <mint/mintbind.h>
#include <stdio.h>
#include "../../tos_errors.h"

enum { TEST_USR1 = 29, TEST_USR2 = 30, TEST_ONESHOT = 0x8000, TEST_NODEFER = 0x10 };
struct test_action {
	long handler;
	unsigned long mask;
	unsigned short flags;
} __attribute__((packed, aligned(2)));

struct test_pollfd { long fd; unsigned short events, revents; };
static volatile int signal_stage;
static volatile unsigned long first_handler_mask;

static void second_handler(long signal)
{
	unsigned long mask = Psigblock(0);
	signal_stage = signal == TEST_USR2 && signal_stage == 1 &&
		(mask & (1UL << TEST_USR2)) && (mask & (1UL << 14)) ? 2 : -1;
}

static void first_handler(long signal)
{
	first_handler_mask = Psigblock(0);
	signal_stage = signal == TEST_USR1 ? 1 : -2;
	if (Pkill(Pgetpid(), TEST_USR2) == 0 && signal_stage == 2 &&
		(unsigned long)Psigblock(0) == first_handler_mask) signal_stage = 3;
}

static int test_mint_calls(void)
{
	unsigned long mask = Psigsetmask(0), usr1 = 1UL << TEST_USR1;
	struct test_action action = { (long)first_handler, 1UL << 14, TEST_ONESHOT | TEST_NODEFER };
	struct test_action old = {0};
	short pipefds[2];
	char byte = 0;

	if (Pkill(Pgetpid(), 0) || Pkill(Pgetpid(), 32) != -64 ||
		trap_1_w(0x11a) != -36) return 1;
	if (Psignal(TEST_USR2, second_handler) ||
		trap_1_wwll(0x137, TEST_USR1, (long)&action, (long)&old) || old.handler) return 2;
	if (Psigblock(usr1) || Pkill(Pgetpid(), TEST_USR1) || (unsigned long)Psigpending() != usr1 || signal_stage) return 3;
	Psigpause(0);
	if (signal_stage != 3 || first_handler_mask != action.mask || Psigpending() ||
		(unsigned long)Psigsetmask(0) != usr1) return 4;
	if (trap_1_wwll(0x137, TEST_USR1, 0L, (long)&old) ||
		old.handler || old.mask != action.mask || old.flags != TEST_NODEFER) return 5;
	Psignal(TEST_USR1, 0);
	Psignal(TEST_USR2, 0);
	Psigsetmask(mask);
	if (Fpipe(pipefds)) return 6;
	/* MiNT's wire mode field uses 0120000 for a FIFO. */
	for (unsigned i = 0; i < 2; i++) {
		unsigned long stat[32] = {0};
		long status = Ffstat64(pipefds[i], stat);
		if (!i && status == TOS_ENOSYS) break; /* Older pTOS revisions. */
		if (status || (stat[3] & 0170000) != 0120000) {
			printf("guest Ffstat64 pipe fd %d: status %ld, mode %lo\n",
				pipefds[i], status, stat[3]);
			return 13;
		}
		if (i == 1) puts("pTOS guest pipe descriptor metadata: PASS");
	}
	struct test_pollfd ready = { pipefds[0], 1, 0xffff };
	if (trap_1_wllll(0x194, (long)&ready, 1L, 0L, 0L) || ready.revents) return 7;
	if (Fwrite(pipefds[1], 1, "Q") != 1) return 8;
#ifdef PTOS_TEST_MINT_CALLS
	struct { struct test_pollfd poll; unsigned long long binding; } bound = { ready, 0 };
	if (trap_1_wllll(0x194, (long)&bound, 0x80000001UL, 0L, 0L) != 1 ||
		bound.poll.revents != 1 || bound.binding) return 11;
	bound.binding = 0x1020304050607080ULL;
	if (trap_1_wllll(0x194, (long)&bound, 0x80000001UL, 0L, 0L) != 1 ||
		bound.poll.revents != 0x20 || bound.binding != 0x1020304050607080ULL) return 12;
#endif
	if (trap_1_wllll(0x194, (long)&ready, 1L, 1L, 0L) != 1 || ready.revents != 1 ||
		Fread(pipefds[0], 1, &byte) != 1 || byte != 'Q') return 8;
	if (Fclose(pipefds[1]) || Fclose(pipefds[0])) return 9;
	if (trap_1_wllll(0x194, 0L, 1025L, 0L, 0L) != -25 ||
		trap_1_wllll(0x194, 0L, 0L, -1L, -2L) != -25 ||
		trap_1_wllll(0x194, 0L, 0L, 0L, 0L)) return 10;
	return 0;
}
