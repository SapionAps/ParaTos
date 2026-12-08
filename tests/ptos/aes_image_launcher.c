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
	puts("pTOS Paratos kernel integration: PASS");
	return 0;
}
