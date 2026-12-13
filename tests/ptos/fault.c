#include <string.h>
#include <mint/osbind.h>

static long invalid_bus_vector(void)
{
	(void)Setexc(2, (void *)1L);
	*(volatile unsigned short *)0xfffffa42UL = 3;
	return 3;
}

int main(int argc, char **argv)
{
	if (argc != 2) return 1;
	if (!strcmp(argv[1], "read"))
		return *(volatile unsigned long *)0x41000000UL;
	if (!strcmp(argv[1], "bus"))
		return Supexec(invalid_bus_vector);
	/* A partial write to a live system variable must fault in the emulator,
	 * rather than falling through to a native low-memory store. */
	*(volatile unsigned char *)0x4bb = 1;
	return 2;
}
