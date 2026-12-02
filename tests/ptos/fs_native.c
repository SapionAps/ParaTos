/* Native comparison process: Pterm preserves the low 16 result bits. */
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <mint/osbind.h>
#include <mint/mintbind.h>

#if defined(__arm__)
/* Independent native probe of the published ARM VDI SVC interface. */
static long native_vdi(void)
{
	struct { short words[8]; unsigned long pointers[3]; } control = {{100, 0, 0, 11, 0, 0, 0, 0}, {0}};
	short input[11] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2}, output[45], points[12];
	struct { void *control; short *intin, *ptsin, *intout, *ptsout; } block = {&control, input, 0, output, points};
	register long r0 __asm__("r0") = 0x73;
	register void *r1 __asm__("r1") = &block;
	__asm__ volatile("svc #2" : "+r"(r0), "+r"(r1) :
		: "r2", "r3", "r4", "r5", "r6", "ip", "lr", "cc", "memory");
	return r0;
}
#endif

/* Run the native libcmini interfaces in the same directory as the guest. */
static int native_search(void)
{
	_DTA a, b;
	_DTA *old = Fgetdta();
	char first[sizeof(a.dta_name)];
	Fsetdta(&a);
	if (Fsfirst("C:/FSCOMP/?.TXT", 0)) return 1;
	strcpy(first, a.dta_name);
	Fsetdta(&b);
	if (Fsfirst("C:/FSCOMP/A.TXT", 0) || b.dta_size != 7 || Fsnext() != -49L)
		return 2;
	Fsetdta(&a);
	if (Fsnext() || !strcmp(first, a.dta_name) || Fsnext() != -49L) return 3;
	Fsetdta(old);
	if (Dsetpath("C:/FSCOMP")) return 4;
	DIR *dir = opendir(".");
	if (!dir) return 4;
	for (int pass = 0; pass < 2; pass++) {
		unsigned int found = 0;
		struct dirent *entry;
		while ((entry = readdir(dir))) {
			if (!strcmp(entry->d_name, "A.TXT")) {
				char bytes[7];
				FILE *file = fopen(entry->d_name, "rb");
				if (!file) return 7;
				size_t n = fread(bytes, 1, sizeof(bytes), file);
				if (fclose(file) || n != sizeof(bytes) || memcmp(bytes, "1234567", n)) return 8;
				found |= 1;
			}
			if (!strcmp(entry->d_name, "B.TXT")) found |= 2;
		}
		if (found != 3) return 5;
		if (!pass) rewinddir(dir);
	}
	return closedir(dir) ? 6 : 0;
}

int main(int argc, char **argv)
{
	if (argc != 2) return 1;
#if defined(__arm__)
	if (argv[1][0] == 'v') return (int)native_vdi();
#endif
	if (argv[1][0] == 'd') return native_search();
	char buffer[128];
	if (argv[1][0] == 'x')
	{
		XATTR value;
		return (int)Fxattr(0, "C:\\FSCOMP\\A.TXT", &value);
	}
	if (argv[1][0] == 'p') return (int)Dpathconf("C:\\FSCOMP\\A.TXT", -1);
	if (argv[1][0] == 'n') return (int)Dgetcwd(buffer, 0, -1);
	if (argv[1][0] == 'r') return (int)Freadlink(-1, buffer, "C:\\FSCOMP\\A.TXT");
	if (argv[1][0] == 's') return (int)trap_1_w(0x150);
	return 2;
}
