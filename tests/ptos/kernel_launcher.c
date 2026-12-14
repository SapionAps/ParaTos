/* Native pTOS test driver. Boot-configured binfmt/shebang handlers launch a
 * new native Paratos process for each ordinary compiled 68k TOS program. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <mint/osbind.h>
#include <mint/mintbind.h>
#include "../../host/ptos/host.h"
#ifdef PTOS_TEST_VDI_AVAILABLE
#include "cdisbind.h"
#endif

/* The ELF startup stack carries both live and saved launch vectors. */
long _stksize = 128L * 1024;

static char *const demo_env[] = {"DEMO=present", NULL};
static char *const cli_env[] = {"DEMO=present", "CHECKARGV0=guest display name", NULL};
static char *const cli_classic_env[] = {"DEMO=present", "CHECKARGV0=", NULL};
static char *const cli_relaunch_env[] = {"DEMO=relaunch", NULL};
static char *const cli_argv_limit_env[] = {"DEMO=argv-limit", NULL};
#ifdef PTOS_TEST_VDI_AVAILABLE
static char surface_variable[sizeof("PTOS_VDI_SURFACE=2147483647")];
static char *const vdi_env[] = {"VDI=required", surface_variable, NULL};
#else
static char *const vdi_env[] = {"VDI=absent", NULL};
#endif
static char *const cli_args[] = {"guest display name", "two words", "", NULL};
static char *const cli_named_no_args[] = {"guest display name", NULL};
static char *const cli_named_short[] = {"guest display name", "plain", NULL};
static char *const cli_classic[] = {"", "plain", NULL};
static char *const cli_inherit[] = {"", NULL};
/* Leave exactly enough room for the nested launch's ARGV block. */
static char inherited_padding[PTOS_GUEST_ENV_MAX - sizeof("DEMO=inherit-limit") -
	sizeof("ARGV=") - sizeof("C:\\CLI.TOS") - sizeof("child") - 1] = "PAD=";
static char *const inherited_env[] = {"DEMO=inherit-limit", inherited_padding, NULL};
static char *const semantics_args[] = {"C:\\SEMANTIC.TOS", NULL};
static char *const filesystem_args[] = {"C:\\FSCOMP.TOS", NULL};
static char *const vdi_args[] = {"C:\\VDI.TOS", NULL};
static char *const read_fault_args[] = {"C:\\FAULT.TOS", "read", NULL};
static char *const write_fault_args[] = {"C:\\FAULT.TOS", "write", NULL};
static char *const bus_fault_args[] = {"C:\\FAULT.TOS", "bus", NULL};
static char *const script_args[] = {"C:/SCRIPT.SH", "two words", "", NULL};
static char *const explicit_args[] = {"C:\\BIN\\para.tos", "C:/CLI.TOS", "two words", "", NULL};
static char *const relaunch_args[] = {"arbitrary native argv zero", "C:/CLI.TOS", NULL};
#ifdef PTOS_TEST_EXEC_REPLACEMENT
static char *const replace_prg_env[] = {"DEMO=replace-prg", NULL};
#endif

static int userspace(void)
{
#if defined(__arm__)
	uint32_t status;
	__asm__ volatile("mrs %0, cpsr" : "=r"(status));
	return (status & 0x1f) == 0x10;
#elif defined(__x86_64__)
	uint16_t selector;
	__asm__ volatile("mov %%cs, %0" : "=r"(selector));
	return (selector & 3) == 3;
#else
#error Unsupported native test architecture
#endif
}

#if defined(GEMDOS_FFORCE32) && !defined(PTOS_TEST_VDI_ONLY)
static int check_high_inheritance(void)
{
	static char *const env[] = {"DEMO=present", "CHECK_HIGH_FD=1", NULL};
	const long high = 65536;
	int ok = 0;
	char byte = 0;
	long fd = Fcreate("HIGHFD.TMP", 0);
	if (fd < 0) return 0;
	if (Fwrite(fd, 1, "H") == 1 && Fseek(0, fd, 0) == 0 &&
	    trap_1_wll(GEMDOS_FFORCE32, high, fd) == 0) {
		/* Exercise the native descriptor even with legacy libc bindings. */
		ok = Pexecve(0, "C:\\CLI.TOS", cli_args, env) == 37 &&
			trap_1_wlll(GEMDOS_FREAD32, high, 1, (long)&byte) == 1 &&
			byte == 'H';
		ok = trap_1_wl(GEMDOS_FCLOSE32, high) == 0 && ok;
	}
	Fclose(fd);
	Fdelete("HIGHFD.TMP");
	return ok;
}
#endif

int main(void)
{
#ifdef PTOS_TEST_EXEC_REPLACEMENT
	enum { semantics_status = 24 };
#else
	enum { semantics_status = 0 };
#endif
	static const struct { const char *name, *path; char *const *argv, *const *envp; long status; } cases[] = {
		{"CLI arguments/environment/files", "C:\\CLI.TOS", cli_args, cli_env, 37},
		{"CLI named argv without operands", "C:\\CLI.TOS", cli_named_no_args, cli_env, 38},
		{"CLI named argv with a short operand", "C:\\CLI.TOS", cli_named_short, cli_env, 38},
		{"CLI classic unnamed tail", "C:\\CLI.TOS", cli_classic, cli_classic_env, 38},
		{"CLI inherited environment at the PRG limit", "C:\\CLI.TOS", cli_inherit, inherited_env, 42},
		{"privileges/overlays/native and guest Pexec", "C:\\SEMANTIC.TOS", semantics_args, demo_env, semantics_status},
		{"filesystem search/metadata/native errors", "C:\\FSCOMP.TOS", filesystem_args, demo_env, 0},
		{"VDI arrays/rasters/workstation cleanup", "C:\\VDI.TOS", vdi_args, vdi_env, 0},
		{"native-image guest read fault", "C:\\FAULT.TOS", read_fault_args, demo_env, 255},
		{"partial low-memory guest write fault", "C:\\FAULT.TOS", write_fault_args, demo_env, 255},
		{"invalid bus-error handler terminates guest", "C:\\FAULT.TOS", bus_fault_args, demo_env, 255},
		{"shebang with 68k interpreter", "C:\\SCRIPT.SH", script_args, demo_env, 42},
		{"explicit emulator CLI", "C:\\BIN\\para.tos", explicit_args, demo_env, 37},
		{"renamed emulator relaunch without binfmt", "C:\\BIN\\RENAMED.TOS", relaunch_args, cli_relaunch_env, 43},
		{"guest relaunch with 1024 arguments", "C:\\CLI.TOS", cli_inherit, cli_argv_limit_env, 46},
#ifdef PTOS_TEST_EXEC_REPLACEMENT
		{"guest PRG replacement with the same PID", "C:\\BIN\\RENAMED.TOS", relaunch_args, replace_prg_env, 44},
#endif
	};
	puts("pTOS Paratos kernel integration: BEGIN");
	memset(inherited_padding + 4, 'x', sizeof(inherited_padding) - 6);
	inherited_padding[sizeof(inherited_padding) - 2] = 'z';
	if (!userspace())
	{
		puts("pTOS Paratos kernel integration: FAIL (native privilege)");
		return 1;
	}
#ifdef PTOS_TEST_MINT_CALLS
	/* The PRG runs in a newly executed native emulator. Its guest must
	 * report the ignored disposition that the kernel inherited. */
	if (Psignal(14, 1L) < 0) return 2;
#endif
#ifdef PTOS_TEST_VDI_AVAILABLE
	CDIS_LAYOUT layout = {CDIS_XRGB8888_LE, 32, 32, 32 * 4};
	long surface = cdis_call(CDIS_SURFACE_CREATE, &layout, sizeof(layout), 0);
	if (surface < 0 || Fcntl(surface, 0, F_SETFD) < 0) {
		puts("pTOS Paratos kernel integration: FAIL (CDIS delegation)");
		return 1;
	}
	snprintf(surface_variable, sizeof(surface_variable), "PTOS_VDI_SURFACE=%ld", surface);
#endif
	for (int round = 0; round < 2; round++)
		for (unsigned int i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
		{
#ifdef PTOS_TEST_VDI_ONLY
			if (cases[i].envp != vdi_env) continue;
#endif
			long result = Pexecve(0, cases[i].path, cases[i].argv, cases[i].envp);
			printf("round %d %s: %ld\n", round + 1, cases[i].name, result);
			if (result != cases[i].status)
			{
				puts("pTOS Paratos kernel integration: FAIL (exit status or cleanup)");
				return 1;
			}
		}
#ifdef PTOS_TEST_VDI_AVAILABLE
	if (Fclose(surface) < 0) return 1;
#endif
#if defined(GEMDOS_FFORCE32) && !defined(PTOS_TEST_VDI_ONLY)
	if (!check_high_inheritance()) {
		puts("pTOS Paratos kernel integration: FAIL (inherited high descriptor)");
		return 1;
	}
	puts("pTOS guest launch with inherited high descriptor: PASS");
#endif
	puts("pTOS Paratos kernel integration: PASS");
	return 0;
}
