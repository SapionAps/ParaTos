/* Executed through Pexecve from emulated 68k code. The inherited file
 * handle, environment and working directory must belong to that caller. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mint/osbind.h>
#include <mint/mintbind.h>

int main(int argc, char **argv)
{
	const char *replacement = getenv("PARATOS_REPLACE_TEST");
	if (replacement) return atoi(replacement) == Pgetpid() ? 24 : 5;
#ifdef PTOS_TEST_MINT_CALLS
	if (argc == 2 && !strncmp(argv[1], "kill:", 5))
		return Pkill((short)atoi(argv[1] + 5), 9) ? 7 : 0;
	if (argc == 2 && !strncmp(argv[1], "signal:", 7))
	{
		/* Give the guest time to enter its pure compute loop. */
		if (trap_1_wllll(0x194, 0L, 0L, 0L, 20L)) return 6;
		return Pkill((short)atoi(argv[1] + 7), 29) ? 7 : 0;
	}
#endif
	if (argc == 2 && !strncmp(argv[1], "pid:", 4))
	{
		char parent[16];
		int length = snprintf(parent, sizeof(parent), "%d", Pgetppid());
		return Fwrite((short)atoi(argv[1] + 4), length, parent) == length ? 0 : 4;
	}
	char path[128] = {0};
	const char *value = getenv("DEMO");
	if (argc != 2 || strcmp(argv[0], "chosen argv zero") || !value || strcmp(value, "present"))
	{
		printf("native child argument/environment check: argc=%d\n", argc);
		return 1;
	}
	long directory = Dgetpath(path, 0);
	const char *relative = path[0] == '\\' || path[0] == '/' ? path + 1 : path;
	if (directory || strcmp(relative, "PTOSDEMO"))
	{
		printf("native child directory check: %s\n", path);
		return 2;
	}
	long written = Fwrite((short)atoi(argv[1]), 6, "native");
	if (written != 6) { printf("native child inherited write: %ld\n", written); return 3; }
	return 23;
}
