#include <stdio.h>
#include <mint/mintbind.h>

int main(void)
{
	char *const argv[] = {"C:\\AES.TOS", NULL};
	char *const envp[] = {NULL};
	puts("pTOS Paratos kernel integration: BEGIN");
	long status = Pexecve(0, argv[0], argv, envp);
	if (status != 0) {
		printf("pTOS Paratos kernel integration: FAIL (status %ld)\n", status);
		return 1;
	}
	char *const exit_argv[] = {argv[0], "callback-exit", NULL};
	status = Pexecve(0, exit_argv[0], exit_argv, envp);
	if (status != 42) {
		printf("pTOS Paratos USERDEF exit: FAIL (status %ld)\n", status);
		return 1;
	}
	char *const desktop_argv[] = {argv[0], "desktop-exit", NULL};
	status = Pexecve(0, desktop_argv[0], desktop_argv, envp);
	if (status != 42) {
		printf("pTOS Paratos desktop USERDEF exit: FAIL (status %ld)\n", status);
		return 1;
	}
	puts("pTOS Paratos kernel integration: PASS");
	return 0;
}
