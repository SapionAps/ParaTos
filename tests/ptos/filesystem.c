/* Ordinary 68k CLI filesystem calls through the native pTOS adapter. */
#include <stdio.h>
#include <string.h>
#include <mint/osbind.h>
#include <mint/mintbind.h>
#include <mint/basepage.h>

_Static_assert(sizeof(_DTA) == 44, "68k DTA ABI");
_Static_assert(sizeof(XATTR) == 52, "68k XATTR ABI");

static int create(const char *path, const char *data, long size)
{
	long file = Fcreate(path, 0);
	if (file < 0) return 1;
	_DOSTIME date = {0x1234, 0x5821};
	long written = Fwrite((short)file, size, data);
	long dated = Fdatime(&date, (short)file, 1);
	long closed = Fclose((short)file);
	return written != size || dated || closed;
}

static int valid(const _DTA *dta)
{
	if (dta->dta_time != 0x1234 || dta->dta_date != 0x5821) return 0;
	if (!strcmp(dta->dta_name, "A.TXT")) return dta->dta_size == 7;
	if (!strcmp(dta->dta_name, "B.TXT")) return dta->dta_size == 11;
	return 0;
}

static int same_native(char operation, long guest_result)
{
	char tail[128] = {1, 0};
	tail[1] = operation;
	long native_result = Pexec(0, "C:/FSNATIVE.TOS", tail, 0);
	/* Native child exit status is the 16-bit Pterm contract. Injected tests
	 * additionally assert that full 32-bit errors reach the guest's D0. */
	return (unsigned short)guest_result == (unsigned short)native_result;
}

/* Issue the original PRG traps independently of the SDK's source bindings. */
static int directory_calls(void)
{
	char first[260], entry[260];
	XATTR attr;
	long status, rc;
	long dir = trap_1_wlw(0x128, (long)"C:/FSCOMP", 0);
	if (dir < 0) return 1;
	if (dir != (uint16_t)dir) return 17;
	short backing = (short)dir;
	if (Fdup(backing) != -37) return 5;
	if (Fclose(backing) != -37) return 6;
	if (Fsync(backing) != 0) return 7;
	long visible = Fopen("C:/FSCOMP/A.TXT", 0);
	if (visible < 0) return 10;
	char tail[128] = {0};
	tail[0] = sprintf(tail + 1, "%d %d", (int)backing, (int)visible);
	BASEPAGE *child = (BASEPAGE *)Pexec(3, "C:/FSOVL.TOS", tail, 0);
	if ((long)child <= 0) return 8;
#ifdef PTOS_TEST_CLONED_GUESTS
	/* Fill the table with both kinds of private cursor. Each wildcard
	 * search keeps its own DTA and has a second match pending. */
	_DTA *original = Fgetdta();
	static union { long dir; _DTA search; } pressure[128];
	unsigned count = 0;
	while (count < sizeof(pressure) / sizeof(*pressure)) {
		if (count & 1) {
			Fsetdta(&pressure[count].search);
			rc = trap_1_wlw(0x4e, (long)"C:/FSCOMP/*.TXT", 0);
			if (!rc && !valid(&pressure[count].search)) return 15;
		} else {
			rc = trap_1_wlw(0x128, (long)"C:/FSCOMP", 0);
			pressure[count].dir = rc;
		}
		if (rc == -35) break;
		if (rc < 0) return 11;
		count++;
	}
	Fsetdta(original);
	if (count < 2 || count == sizeof(pressure) / sizeof(*pressure)) return 12;
#endif
	long result = Pexec(6, "", child, 0);
#ifdef PTOS_TEST_CLONED_GUESTS
	while (count) {
		count--;
		if (count & 1) {
			_DTA *dta = &pressure[count].search;
			long first_size = dta->dta_size;
			Fsetdta(dta);
			if (trap_1_w(0x4f) || !valid(dta) || dta->dta_size == first_size ||
				trap_1_w(0x4f) != -49L) return 16;
		} else if (trap_1_wl(0x12b, pressure[count].dir)) return 13;
	}
	Fsetdta(original);
#endif
	if (result != 32) {
		printf("directory clone backing %d child result %ld\n", (int)backing, result);
		return 9;
	}
	char byte;
	if (Fread(visible, 1, &byte) != 1 || byte != '2' || Fclose(visible)) return 14;
	if (trap_1_wwll(0x129, 2, dir, (long)first) != -64 ||
		trap_1_wwll(0x129, sizeof(first), dir, (long)first) ||
		trap_1_wl(0x12a, dir)) return 2;
	int first_read = 1, found = 0;
	for (;;) {
		status = -1;
		rc = trap_1_wwllll(0x142, sizeof(entry), dir, (long)entry,
			(long)&attr, (long)&status);
		if (rc) break;
		if (first_read && (memcmp(entry, first, 4) || strcmp(entry + 4, first + 4)))
			return 3;
		first_read = 0;
		if (!strcmp(entry + 4, "A.TXT")) {
			uint32_t index;
			memcpy(&index, entry, sizeof(index));
			if (status || attr.st_size != 7 || (uint32_t)attr.st_ino != index)
				return 4;
			found = 1;
		}
	}
	return rc != -49 || !found || trap_1_wl(0x12b, dir) ||
		trap_1_wl(0x12b, dir) != -37;
}

int main(void)
{
	if (Dcreate("C:/FSCOMP")) return 1;
	if (create("C:/FSCOMP/A.TXT", "1234567", 7) ||
		create("C:/FSCOMP/B.TXT", "12345678901", 11)) return 2;
	int dir_result = directory_calls();
	if (dir_result) return 16 + dir_result;
	_DISKINFO disk;
	if (Dfree(&disk, 3) || disk.b_free <= 0 || disk.b_free > disk.b_total ||
		disk.b_secsiz != 512 || disk.b_clsiz <= 0) return 3;
	_DTA first, second, saved;
	_DTA *original = Fgetdta();
	Fsetdta(&first);
	if (Fsfirst("C:/FSCOMP/*.TXT", 0) || !valid(&first)) return 4;
	saved = first;
	Fsetdta(&second);
	if (Fsfirst("C:/FSCOMP/A.TXT", 0) || strcmp(second.dta_name, "A.TXT") ||
		second.dta_size != 7) return 5;
	/* A nested overlay owns its DTA and search without replacing the
	 * parent's native search cursor. The overlay deliberately leaves it set. */
	char tail[128] = {0};
	for (int cycle = 0; cycle < 16; cycle++)
	for (int mode = 4; mode <= 6; mode += 2)
	{
		BASEPAGE *child = (BASEPAGE *)Pexec(3, "C:/FSOVL.TOS", tail, 0);
		if ((long)child <= 0) return 6;
		void *environment = child->p_env;
		long status = Pexec(mode, "", child, 0);
		if (status != 31)
		{
			printf("filesystem overlay cycle %d mode %d: %ld\n", cycle, mode, status);
			return 6;
		}
		if (mode == 4 && (Mfree(environment) || Mfree(child))) return 6;
	}
	if (Fgetdta() != &second) return 7;
	Fsetdta(&first);
	XATTR metadata;
	if (!same_native('d', 0) || !same_native('x', Fxattr(0, "C:/FSCOMP/A.TXT", &metadata)) ||
		!same_native('p', Dpathconf("C:/FSCOMP/A.TXT", -1)) ||
		!same_native('s', trap_1_w(0x150))) return 8;
	memcpy(&second, &first, sizeof(second));
	Fsetdta(&second);
	if (Fsnext() || !valid(&second) || !strcmp(first.dta_name, second.dta_name)) return 9;
	Fsetdta(&first);
	if (Fsnext() != -49L || memcmp(&first, &saved, sizeof(first))) return 10;
	Fsetdta(&second);
	if (Fsnext() != -49L) return 11;
	char directory[128], classic[128];
	long cwd = Dgetcwd(directory, 0, sizeof(directory));
	if (cwd || Dgetpath(classic, 0) || strcmp(directory, classic)) return 12;
	memset(directory, 0x5a, sizeof(directory));
	if (!same_native('n', Dgetcwd(directory, 0, -1)) ||
		!same_native('r', Freadlink(-1, directory, "C:/FSCOMP/A.TXT"))) return 14;
	for (unsigned int i = 0; i < sizeof(directory); i++) if ((unsigned char)directory[i] != 0x5a) return 15;
	Fsetdta(original);
	if (Fdelete("C:/FSCOMP/A.TXT") || Fdelete("C:/FSCOMP/B.TXT") ||
		Ddelete("C:/FSCOMP")) return 13;
	puts("pTOS filesystem compatibility: PASS");
	return 0;
}
