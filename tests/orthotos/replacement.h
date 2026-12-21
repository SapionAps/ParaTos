#ifndef ORTHOTOS_TEST_REPLACEMENT_H
#define ORTHOTOS_TEST_REPLACEMENT_H

#include <mint/osbind.h>
#include <mint/mintbind.h>
#include "../../tos_errors.h"
#include "pexecve.h"

#define REPLACEMENT_EXIT 82
#define REPLACEMENT_GATE "C:\\EXECRDY.TMP"

/* R completes immediately, W waits for the resumed Pvfork parent. The rest
 * of the argument records the PID from before replacement. */
static long replace_image(const char *target, char mode)
{
	static const char digits[] = "0123456789abcdef";
	const char *const envp[] = {0};
	char argument[10];
	const char *const argv[] = {"", argument, 0};
	unsigned long pid = Pgetpid();

	argument[0] = mode;
	argument[9] = 0;
	for (int i = 8; i > 0; i--) {
		argument[i] = digits[pid & 15];
		pid >>= 4;
	}
	return trap_1_wwlll(GEMDOS_PEXECVE, 200, target, argv, envp);
}

static int replacement_exit(const char *argument)
{
	unsigned long pid = 0;
	for (int i = 1; i < 9; i++) {
		unsigned int digit = argument[i];
		if (digit >= '0' && digit <= '9') digit -= '0';
		else if (digit >= 'a' && digit <= 'f') digit -= 'a' - 10;
		else return 2;
		pid = (pid << 4) | digit;
	}
	if (pid != (unsigned long)Pgetpid() || argument[9]) return 3;
	if (argument[0] == 'W') {
		long fd;
		while ((fd = Fopen(REPLACEMENT_GATE, 0)) == TOS_EFILNF) Syield();
		if (fd < 0 || Fclose(fd)) return 4;
	}
	return REPLACEMENT_EXIT;
}

#if CONF_WITH_FORK
static int vfork_replace(const char *target)
{
	long status, fd, child;
	(void)Fdelete(REPLACEMENT_GATE);
	child = Pvfork();
	if (!child) {
		/* A failed exec must keep this child running. The parent can
		 * release the gate only after the successful replacement. */
		if (replace_image("C:\\NOSUCH.ELF", 'W') != TOS_EFILNF) Pterm(5);
		Syield();
		fd = Fopen(REPLACEMENT_GATE, 0);
		if (fd != TOS_EFILNF) {
			if (fd >= 0) Fclose(fd);
			Pterm(5);
		}
		replace_image(target, 'W');
		Pterm(6);
	}
	if (child < 0 || Pwaitpid(child, 1, 0)) return 7;
	fd = Fcreate(REPLACEMENT_GATE, 0);
	if (fd < 0 || Fclose(fd)) return 8;
	status = Pwaitpid(child, 0, 0);
	if (Fdelete(REPLACEMENT_GATE) || Pwaitpid(child, 1, 0) != TOS_EFILNF) return 9;
	return (unsigned long)status == ((unsigned long)child << 16 | REPLACEMENT_EXIT) ? 0 : 10;
}
#endif

#endif
