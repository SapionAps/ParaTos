/* Native recipient of a classic PRG's pathname launch. */
#include <mint/mintbind.h>
#if CONF_WITH_EXEC_REPLACE
#include "replacement.h"
#endif

int check_vectors(int argc, const char *const argv[], const char *const envp[]);

__asm__(
	".text\n"
	".globl _start\n"
	"_start:\n"
	" move.l (%sp),%d0\n"
	" lea 4(%sp),%a0\n"
	" move.l %d0,%d1\n"
	" lsl.l #2,%d1\n"
	" pea 4(%a0,%d1.l)\n"
	" move.l %a0,-(%sp)\n"
	" move.l %d0,-(%sp)\n"
	" jsr check_vectors\n"
	" move.w %d0,-(%sp)\n"
	" move.w #0x4c,-(%sp)\n"
	" trap #1\n");

static int equal(const char *actual, const char *expected)
{
	if (!actual) return 0;
	while (*expected && *actual == *expected) {
		actual++;
		expected++;
	}
	return *actual == *expected;
}

int check_vectors(int argc, const char *const argv[], const char *const envp[])
{
#if CONF_WITH_EXEC_REPLACE
	if (argc == 1 && equal(argv[0], "replace-to-prg")) {
		replace_image("C:\\STAGED.PRG", 'R');
		return 11;
	}
	if (argc == 2 && argv[1][0] == 'W')
		return replacement_exit(argv[1]);
#if CONF_WITH_FORK
	if (argc == 1 && equal(argv[0], "vfork-to-prg"))
		return vfork_replace("C:\\STAGED.PRG");
#endif
#endif
	if ((argc != 4 && argc != 5) || argv[argc] ||
	    !equal(argv[1], "") || !equal(argv[2], "two words") ||
	    !equal(argv[3], "literal\"quote") ||
	    !equal(envp[0], "KEY=two words") || !equal(envp[1], "FLAG=") || envp[2])
		return 1;
	if (argc == 5) {
		unsigned long pid = 0;
		const char *digits = argv[4];
		for (int i = 0; i < 8; i++) {
			unsigned int digit = *digits++;
			if (digit >= '0' && digit <= '9') digit -= '0';
			else if (digit >= 'a' && digit <= 'f') digit -= 'a' - 10;
			else return 2;
			pid = (pid << 4) | digit;
		}
		return !*digits && equal(argv[0], "legacy name") && pid == (unsigned long)Pgetpid() ? 78 : 2;
	}
	if (equal(argv[0], "C:\\VECTORS.ELF")) return 79;
	return equal(argv[0], "legacy name") ? 80 : 3;
}
