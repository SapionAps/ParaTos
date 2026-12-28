#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mint/osbind.h>
#include <mint/mintbind.h>
#include <mint/basepage.h>
#include "../../tos_errors.h"
#include "virtual_super.h"
#ifdef PTOS_TEST_MINT_CALLS
#include "mint_calls.h"
#include "../socket_traps.h"
#endif

static char empty_tail[128];
extern char **environ;
enum { SS_OSFEATURES = 7 };

#ifdef PTOS_TEST_FORK
static volatile int fork_global;

static int check_fork(int wait_for_exit)
{
	volatile int local = 17;
	fork_global = 19;
	int parent = Pgetpid();
	long fd = Fcreate("C:/FORK.TMP", 0);
	long cursor = trap_1_wlw(0x128, (long)"C:/", 1);
	if (fd < 0 || cursor < 0) return 1;
	long child = wait_for_exit ? Pvfork() : Pfork();
	if (!child)
	{
		if (Pgetpid() == parent || Pgetppid() != parent || local != 17 || fork_global != 19)
			return 2;
		if (trap_1_wl(0x12b, cursor) != TOS_EIHNDL) return 3;
		long child_file = Fcreate("C:/FORKCH.TMP", 0);
		if (child_file < 0 || Fwrite((short)child_file, 1, "x") != 1 ||
			Fclose((short)child_file) || Fdelete("C:/FORKCH.TMP")) return 3;
		local = fork_global = 0;
		if (Fwrite((short)fd, 1, "x") != 1 || Fclose((short)fd)) return 3;
		Pterm(23);
	}
	/* Pvfork must already have released a terminated child. The parent's
	 * descriptor still exists and shares the child's updated file position. */
	if (child <= 0 ||
		Pwaitpid((short)child, wait_for_exit ? 1 : 0, NULL) != ((child << 16) | 23))
		return 4;
	if (local != 17 || fork_global != 19 || Pgetpid() != parent) return 5;
	if (Fseek(0, (short)fd, 1) != 1 || Fclose((short)fd) || Fdelete("C:/FORK.TMP") ||
		trap_1_wl(0x12a, cursor) || trap_1_wl(0x12b, cursor)) return 6;
	return 0;
}

#ifdef PTOS_TEST_EXEC_REPLACEMENT
static int check_vfork_exec(void)
{
	long child = Pvfork();
	if (!child)
	{
		char env[40] = {0};
		snprintf(env, sizeof(env) - 1, "PARATOS_REPLACE_TEST=%d", Pgetpid());
		Pexec(200, "C:/NATIVE.TOS", empty_tail, env);
		Pterm(1);
	}
	return child > 0 && Pwaitpid((short)child, 0, NULL) == ((child << 16) | 24);
}
#endif
#endif

static int check_mxalloc(void)
{
	/* FreeMiNT ignores the historical 0x08 bit called MX_MPROT in the headers. */
	short mode = MX_PREFTTRAM | MX_GLOBAL | MX_MPROT;
	long available = (long)Malloc(-1L);
	if (available <= 0 || (long)Mxalloc(-1L, mode) != available) return 1;
	long address = (long)Mxalloc(64L, mode);
	if (address <= 0) return 2;
	volatile unsigned char *block = (volatile unsigned char *)address;
	block[63] = 0x5a;
	if (block[63] != 0x5a || Mfree((void *)address)) return 3;
	if ((long)Malloc(-1L) != available ||
		(long)Mxalloc(64L, MX_TTRAM | MX_GLOBAL | MX_MPROT) != TOS_ENSMEM ||
		(long)Mxalloc(64L, MX_PREFTTRAM | MX_SUPERVISOR | MX_MPROT) != TOS_EINVAL)
		return 4;
	return 0;
}

#ifdef PTOS_TEST_MINT_CALLS
static volatile int compute_signal;

static void compute_handler(long signal)
{
	compute_signal = signal == TEST_USR1;
}

static int check_signal_checkpoint(void)
{
	char command[128] = {0};
	command[0] = snprintf(command + 1, sizeof(command) - 1, "signal:%d", Pgetpid());
	if (Psignal(TEST_USR1, compute_handler)) return 1;
	long pid = Pexec(100, "C:\\NATIVE.TOS", command, 0L);
	if (pid <= 0) return 2;
	/* No guest trap may be needed to run the handler. NATIVE.TOS is a
	 * separate kernel PROCESS outside this emulator's peer list. */
	for (volatile unsigned long i = 0; i < 10000000UL && !compute_signal; i++) {}
	int seen = compute_signal;
	long waited = Pwaitpid((short)pid, 0, 0L);
	Psignal(TEST_USR1, 0);
	return seen && waited == (pid << 16) ? 0 : 3;
}
#endif

static int overlay(int mode)
{
	short drive = Dgetdrv();
	char directory[128], after[128];
	if (Dgetpath(directory, 3)) return 6;
	long parent = Fcreate("C:/OVLTEST/PARENT.TMP", 0);
	if (parent < 6 || parent > 255 || Fwrite((short)parent, 6, "parent") != 6) return 8;
	long available = (long)Malloc(-1L);
	long console = Fdup(1), redirected = Fcreate("C:/OVLTEST/LOAD.TMP", 0);
	if (console < 0 || redirected < 0 || Fforce(1, (short)redirected) || Dsetpath("C:/OVLTEST")) return 12;
	BASEPAGE *bp = (BASEPAGE *)Pexec(3, "C:/OVERLAY.TOS", empty_tail, 0);
	if ((long)bp <= 0) return 1;
	/* PE_LOAD inherited the redirected stream and directory. Restore the
	 * parent's state before PE_GO; the child must retain its loaded state. */
	char restored[132];
	sprintf(restored, "C:\\%s", directory);
	if (Fforce(1, (short)console) || Fclose((short)console) || Fclose((short)redirected) || Dsetpath(restored)) return 13;
	void *environment = bp->p_env;
	bp->p_cmdlin[1] = parent;
	long result = Pexec(mode, "", bp, 0);
	if (result != 23) { fprintf(stderr, "overlay mode %d returned %ld\n", mode, result); return 2; }
	if (Dgetdrv() != drive || Dgetpath(after, 3) || strcmp(directory, after)) return 7;
	if (Fseek(0, (short)parent, 1) != 6 || Fclose((short)parent) || Fdelete("C:/OVLTEST/PARENT.TMP")) return 9;
	(void)Cconws("parent console restored\r\n");
	if (mode == 4)
	{
		if (Fclose((unsigned char)bp->p_cmdlin[1]) != -37L || Fclose((unsigned char)bp->p_cmdlin[2]) != -37L) return 10;
		if (Mfree(environment) || Mfree(bp)) return 3;
	}
	else if (Mfree(bp) != -40L) return 4;
	long fd = Fopen("C:/OVLTEST/LEAK.TMP", 0);
	if (fd < 0 || Fseek(0, (short)fd, 2) != 7 || Fclose((short)fd) || Fdelete("C:/OVLTEST/LEAK.TMP")) return 11;
	fd = Fopen("C:/OVLTEST/LOAD.TMP", 0);
	if (fd < 0 || Fseek(0, (short)fd, 2) != 6 || Fclose((short)fd) || Fdelete("C:/OVLTEST/LOAD.TMP")) return 14;
	return (long)Malloc(-1L) == available ? 0 : 5;
}

static long supervisor(void)
{
	volatile long preserved = 0x12345678L;
	unsigned short sr;
	__asm__ volatile("move.w %%sr,%0" : "=d"(sr));
	if (!(sr & 0x2000) || Super(1L) != -1L) return 1;
	char message[] = "guest supervisor I/O\n";
	if (Fwrite(1, sizeof(message) - 1, message) != sizeof(message) - 1) return 4;
	int result = overlay(6);
	if (result) { fprintf(stderr, "supervisor overlay check: %d\n", result); return 2; }
	if (preserved != 0x12345678L || Super(1L) != -1L) return 3;
	return 23;
}

static int check_cwd_metadata(void)
{
	/* The guest STAT starts with the 64-bit device, inode and mode. Bash
	 * compares this identity with entries discovered from the parent. */
	unsigned long current[32], parent[32], candidate[32];
	long status = trap_1_wwll(0x14b, 0, (long)".", (long)current);
	if (status == TOS_ENOSYS) return 1; /* older kernels use Fxattr */
	if (status || (current[3] & 0170000) != 0040000 ||
		trap_1_wwll(0x14b, 0, (long)"..", (long)parent) ||
		trap_1_wwll(0x14b, 1, (long)"../PTOSDEMO", (long)candidate))
		return 0;
	if (!memcmp(current, parent, 3 * sizeof(long)) ||
		memcmp(current, candidate, 3 * sizeof(long))) return 0;
	puts("pTOS guest current-directory metadata: PASS");
	return 1;
}

static int native_launch(void)
{
	Dsetdrv(2); /* The boot volume can differ from the kernel's initial U: root. */
	if (Dcreate("C:/PTOSDEMO") || Dsetpath("C:/PTOSDEMO")) return 1;
	if (!check_cwd_metadata()) return 14;
	long fd = Fcreate("shared.tmp", 0);
	if (fd < 0 || Fwrite((short)fd, 5, "guest") != 5) return 2;
	char tail[128] = {0};
	char handle[16];
	snprintf(handle, sizeof(handle), "%ld", fd);
	char *argv[] = {"chosen argv zero", handle, NULL};
	/* Guest GEMDOS has no 0x193. The m68k binding falls back to Pexec,
	 * and the adapter forwards the decoded vector to native Pexecve. */
	long launched = Pexecve(0, "C:/NATIVE.TOS", argv, environ);
	if (launched != 23) { printf("m68k Pexecve fallback result: %ld\n", launched); return 3; }
	/* A fresh Paratos process must be selected by the kernel for a 68k
	 * target too. This short tail overrides the inherited parent's ARGV. */
	tail[0] = sprintf(tail + 1, "'two words' ''");
	launched = Pexec(0, "C:/CLI.TOS", tail, 0);
	if (launched != 37) { printf("guest Pexec result: %ld\n", launched); return 9; }
	launched = Pexec(0, "C:/SCRIPT.SH", tail, 0);
	if (launched != 42) { printf("guest shebang Pexec result: %ld\n", launched); return 10; }
	static const char extended_env[] = "DEMO=present\0ARGV=NULL:2\0C:/CLI.TOS\0two words\0 \0";
	tail[0] = 127;
	strcpy(tail + 1, "'two words' ''\rignored");
	if (Pexec(0, "C:/CLI.TOS", tail, 0) != 37 ||
		Pexec(0, "C:/CLI.TOS", tail, extended_env) != 37) return 11;
	tail[0] = sprintf(tail + 1, "plain");
	if (Pexec(0, "C:/CLI.TOS", tail, 0) != 38 ||
		Pexec(0, "C:/CLI.TOS", empty_tail, 0) != 38) return 12;
	static char raw_short[128] = "\014plain  again";
	static char raw_extended[128] = "\177'raw  display'\rpadding";
	static const char raw_env[] = "DEMO=rawextended\0ARGV=NULL:2\0original guest name\0two words\0 \0";
	raw_short[127] = raw_extended[127] = 0x5a;
	long child = Pexec(100, "C:/CLI.TOS", raw_short, "DEMO=rawshort\0");
	if (child <= 0 || Pwaitpid((short)child, 0, NULL) != (child << 16 | 39) ||
		Pexec(0, "C:/CLI.TOS", raw_extended, raw_env) != 40) return 13;
#ifndef PTOS_TEST_EXEC_REPLACEMENT
	/* Older kernels must reject replacement without spawning a child. */
	if (Pexec(200, "C:/NATIVE.TOS", tail, 0) != -32L) return 4;
#endif
	if (Fseek(0, (short)fd, 0) != 0) return 5;
	char bytes[16] = {0};
	if (Fread((short)fd, sizeof(bytes), bytes) != 11 || strcmp(bytes, "guestnative")) return 6;
	if (Fclose((short)fd) || Fdelete("shared.tmp")) return 7;
	if (Dsetpath("C:/") || Ddelete("C:/PTOSDEMO")) return 8;
	return 0;
}

int main(void)
{
	const char *value = getenv("DEMO");
	if (!value || strcmp(value, "present")) return 1;
	if (Super(1L) != 0) return 2;
	if (Ssystem(SS_OSFEATURES, 0, 0) != 0) return 14;
	long old = Super(0L);
	long mode = Super(1L);
	Super(old);
	if (mode != -1 || Super(1L) != 0) return 3;
	if (*(volatile unsigned long *)0x42e != 0x01000000UL) return 4;
	if (*(volatile unsigned long *)0x436 != 0x01000000UL) return 4;
	long cpu = -1, fpu = -1;
	if (Ssystem(S_GETCOOKIE, 0x5f435055L, &cpu) || cpu != 20) return 5;
	if (Ssystem(S_GETCOOKIE, 0x5f465055L, &fpu) || fpu != 0x00040000L) return 5;
	long capacity = -1, tag = -1;
	if (Ssystem(S_GETCOOKIE, 0L, &capacity) || capacity != 3 ||
		Ssystem(S_GETCOOKIE, 1L, &tag) || tag != 0x5f435055L ||
		Ssystem(S_GETCOOKIE, 2L, 0L) != 0x5f465055L ||
		Ssystem(S_GETCOOKIE, 3L, 0L) != 0 || Ssystem(S_GETCOOKIE, 4L, 0L) != -1L) return 15;
	volatile unsigned long *ticks = (volatile unsigned long *)0x4ba;
	unsigned long before = *ticks;
	unsigned long count;
	for (count = 0; count < 1000000UL && *ticks == before; count++) {}
	if (*ticks == before) return 6;
	if ((unsigned long)Ssystem(S_GETLVAL, 0x4baL, 0) < before) return 7;
	if ((unsigned char)Ssystem(S_GETBVAL, 0x4baL, 0) != *(volatile unsigned char *)0x4ba) return 8;
	if (Ssystem(S_SETLVAL, 0x4baL, 1) != -36L || Ssystem(S_SETBVAL, 0x4bbL, 1) != -25L) return 9;
	if (Ssystem(0x1234, 0, 0) != -32L) return 10;
	int allocation = check_mxalloc();
	if (allocation) { printf("guest Mxalloc compatibility check: %d\n", allocation); return 31; }
	if (Dcreate("C:/OVLTEST")) return 16;
	if (Supexec(supervisor) != 23 || Super(1L) != 0) return 11;
	int virtual_super = virtual_super_test();
	if (virtual_super) { printf("virtual supervisor check: %d\n", virtual_super); return 32; }
	puts("ParaTOS virtual supervisor and external FPU probe: PASS");
	for (int i = 0; i < 3; i++)
		if (overlay(4) || overlay(6)) return 12;
	if (Ddelete("C:/OVLTEST")) return 17;
#ifdef PTOS_TEST_FORK
	for (int vfork = 0; vfork <= 1; vfork++)
	{
		int result = check_fork(vfork);
		if (result) { printf("guest %s check: %d\n", vfork ? "Pvfork" : "Pfork", result); return 33; }
	}
#ifdef PTOS_TEST_EXEC_REPLACEMENT
	if (!check_vfork_exec()) { puts("guest Pvfork replacement check failed"); return 33; }
#endif
	puts("pTOS guest Pfork and Pvfork: PASS");
#endif
	int native = native_launch();
	if (native) { printf("native launch check: %d\n", native); return 13; }
#ifdef PTOS_TEST_MINT_CALLS
	if (Psignal(14, 0) != 1L) return 28;
	int calls = test_mint_calls();
	if (calls) { printf("guest MiNT call check: %d\n", calls); return 29; }
	int checkpoint = check_signal_checkpoint();
	if (checkpoint) { printf("guest native signal checkpoint: %d\n", checkpoint); return 30; }
	puts("pTOS guest pipe, poll and signals: PASS");
	int sockets = test_socket_traps();
	if (sockets) { printf("guest MiNT socket ABI check: %d\n", sockets); return 32; }
	puts("pTOS guest FreeMiNT socket ABI: PASS");
#endif
	puts("pTOS guest semantics: PASS");
#ifdef PTOS_TEST_EXEC_REPLACEMENT
	/* Failed replacement returns to the old guest. The new image checks the
	 * original native PID and exits with 24 after a successful replacement. */
	char replacement_env[64] = {0};
	int pid = Pgetpid();
	snprintf(replacement_env, sizeof(replacement_env) - 1, "PARATOS_REPLACE_TEST=%d", pid);
	if (pid <= 0 || Pexec(200, "C:/MISSING.TOS", empty_tail, replacement_env) != -33L ||
		Pgetpid() != pid) return 19;
	long replacement = Pexec(200, "C:/NATIVE.TOS", empty_tail, replacement_env);
	printf("guest Pexec(200) unexpectedly returned: %ld\n", replacement);
	return 18;
#else
	return 0;
#endif
}
