/* A classic PRG using only the historical GEMDOS bindings. No runtime
 * helper participates in these calls or in the child entry convention. */
#include <mint/osbind.h>
#include <mint/mintbind.h>
#include <mint/basepage.h>
#include <stdio.h>
#include "../../tos_errors.h"
#include "pclone.h"
#include "pexecve.h"
#include "psetunimpl.h"
#if CONF_WITH_EXEC_REPLACE
#include "replacement.h"
#endif
#include "../socket_traps.h"
#define STR_(n) #n
#define STR(n) STR_(n)
#include "../ptos/virtual_super.h"
#define CHECK(expr) do { if (!(expr)) { Cconws("OrthoTOS Pexec FAIL line " STR(__LINE__) "\r\n"); Pterm(1); } } while (0)
extern const unsigned char child_code[], child_end[];
extern long staged_trap_span(void);
__asm__(".text\n"
	"child_code:\n"
	" move.l 4(%sp),%a1\n"
	" move.l %sp,%d0\n"
	" add.l #0x28,%d0\n"
	" cmp.l 4(%a1),%d0\n"
	" bne.s 1f\n"
	" cmpa.l #0,%a0\n"
	" bne.s 1f\n"
	" lea child_code(%pc),%a2\n"
	" cmpa.l 8(%a1),%a2\n"
	" bne.s 1f\n"
	" move.l %a1,%a2\n"
	" lea 2048(%a2),%sp\n" /* hand off the initial stack before shrinking */
	" move.l #4096,-(%sp)\n"
	" move.l %a2,-(%sp)\n"
	" clr.w -(%sp)\n"
	" move.w #0x4a,-(%sp)\n"
	" trap #1\n"
	" tst.l %d0\n"
	" bne.s 1f\n"
	" trap #1\n" /* repeat the same shrink using its intact trap frame */
	" lea 12(%sp),%sp\n"
	" tst.l %d0\n"
	" bne.s 1f\n"
	" move.l %a2,%a1\n"
	" move.w #0x1234,256+128(%a1)\n"
	"3: tst.b 256+130(%a1)\n"
	" beq.s 4f\n"
	" move.w #0xff,-(%sp)\n" /* Syield */
	" trap #1\n"
	" addq.l #2,%sp\n"
	" bra.s 3b\n"
	"4:\n"
	" move.w #0x1234,-(%sp)\n"
	" bra.s 2f\n"
	"1: move.w #1,-(%sp)\n"
	"2: move.w #0x4c,-(%sp)\n"
	" trap #1\n"
	"child_end:\n");
void diagnostic(unsigned long value)
{
	static const char digits[] = "0123456789abcdef";
	char out[10]; out[8] = ' '; out[9] = 0;
	for (int i = 7; i >= 0; --i) { out[i] = digits[value & 15]; value >>= 4; }
	Cconws(out);
}
static char tail[128];
static char env[] = "X=staged\0";
static const char vectors_path[] = "C:\\VECTORS.ELF";
static char extended_tail[128] = {127};
static const char staged_path[] = "C:\\STAGED.PRG";
static const char *const vector_argv[] = {"custom name", "", "two words", "literal\"quote", NULL};
static const char *const invalid_prg_env[] = {"KEY=two words", "", "FLAG=", NULL};

static void replace_with_vectors(void)
{
	static char block[] = "KEY=two words\0FLAG=\0ARGV=NULL:1\0legacy name\0"
		"placeholder\0two words\0literal\"quote\0" "00000000\0";
	static const char hex[] = "0123456789abcdef";
	char *digits = block + sizeof(block) - sizeof("00000000\0");
	unsigned long pid = Pgetpid();
	for (int i = 7; i >= 0; i--) {
		digits[i] = hex[pid & 15];
		pid >>= 4;
	}
	Pexec(200, vectors_path, extended_tail, block);
	CHECK(0);
}

static void test_path_vectors(void)
{
	static char classic[128] = "\0\"\" \"two words\" 'literal\"quote'";
	static char environment[] = "KEY=two words\0FLAG=\0ARGV=\0unused\0";
	static char extended[] = "KEY=two words\0FLAG=\0ARGV=NULL:1\0legacy name\0"
		"placeholder\0two words\0literal\"quote\0";
	static char replace[128] = "\003EXV";
	static const char *const compact_argv[] = {"", "one", "two", NULL};
	static const char *const compact_env[] = {"KEY=two words", "FLAG=", NULL};
	long pid;

	classic[0] = sizeof("\"\" \"two words\" 'literal\"quote'") - 1;
	CHECK(Pexec(0, vectors_path, classic, environment) == 79);
	CHECK(Pexec(0, vectors_path, extended_tail, "FLAG=\0") == TOS_EPLFMT);
	pid = Pexec(100, vectors_path, extended_tail, extended);
	CHECK(pid > 0 && (unsigned long)Pwaitpid(pid, 0, 0) == ((unsigned long)pid << 16 | 80));
	CHECK(Pwaitpid(pid, 1, 0) == TOS_EFILNF);
	CHECK(Pexec(0, staged_path, replace, 0) == 78);
	CHECK(trap_1_wwlll(GEMDOS_PEXECVE, 0, staged_path, compact_argv, compact_env) == 81);
	CHECK(trap_1_wwlll(GEMDOS_PEXECVE, 0, staged_path, vector_argv, compact_env) == 77);
	CHECK(trap_1_wwlll(GEMDOS_PEXECVE, 0, staged_path, vector_argv, invalid_prg_env) == 1);
	pid = trap_1_wwlll(GEMDOS_PEXECVE, 100, staged_path, vector_argv, invalid_prg_env);
	CHECK(pid > 0 && (unsigned long)Pwaitpid(pid, 0, 0) == ((unsigned long)pid << 16 | 1));
#if CONF_WITH_EXEC_REPLACE
	{
		static char invalid_replace[128] = "\003BAD";
		static char prg_replace[128] = "\003REP";
		static const char *const elf_replace[] = {"replace-to-prg", NULL};
		static const char *const empty_env[] = {NULL};
		CHECK(Pexec(0, staged_path, invalid_replace, 0) == 1);
		CHECK(Pexec(0, staged_path, prg_replace, 0) == REPLACEMENT_EXIT);
		CHECK(trap_1_wwlll(GEMDOS_PEXECVE, 0, vectors_path, elf_replace, empty_env) == REPLACEMENT_EXIT);
		Cconws("OrthoTOS PRG and ELF image replacement: PASS\r\n");
#if CONF_WITH_FORK
		{
			static char prg_vfork[128] = "\003VFL";
			static const char *const elf_vfork[] = {"vfork-to-prg", NULL};
			CHECK(Pexec(0, staged_path, prg_vfork, 0) == 0);
			CHECK(trap_1_wwlll(GEMDOS_PEXECVE, 0, vectors_path, elf_vfork, empty_env) == 0);
			Cconws("OrthoTOS Pvfork mixed ELF and PRG replacement: PASS\r\n");
		}
#endif
	}
#endif
	Cconws("OrthoTOS classic Pexec vectors and replacement: PASS\r\n");
}

static void stage(int create, int mode)
{
	BASEPAGE *bp = (BASEPAGE *)Pexec(create, (void *)(create == 7 ? 0x7 : 0), tail, env);
	CHECK((long)bp > 0);
	CHECK(bp->p_reserved == (char *)(create == 7 ? 7 : 0));
	char *old_env = bp->p_env;
	CHECK(old_env && old_env[0] == 'X');
	CHECK(bp->p_cmdlin[126] == '!');
	CHECK(Mshrink(bp, 8192) == 0);
	CHECK(Mshrink(bp, 0x10000000L) == TOS_EGSBF);
	unsigned char *text = (unsigned char *)(bp + 1);
	CHECK(child_end - child_code <= 128);
	for (int i = 0; i < child_end - child_code; ++i) text[i] = child_code[i];
	bp->p_tbase = (char *)text;
	bp->p_tlen = child_end - child_code;
	if (mode == 104) text[130] = 1;
	long rc = Pexec(mode, 0, bp, 0);
	if (mode >= 100) {
		CHECK(rc > 0);
		long pid = rc;
		if (mode == 104) {
			CHECK(Mfree(bp) < 0 && Mfree(old_env) < 0);
			CHECK(Mshrink(bp, 512) < 0);
			CHECK(Pexec(104, 0, bp, 0) < 0);
			text[130] = 0;
		}
		rc = Pwaitpid(pid, 0, 0);
		CHECK((rc >> 16) == pid && (rc & 0xff) == 0x34);
		CHECK(Pwaitpid(pid, 1, 0) == TOS_EFILNF);
	} else if (rc != 0x1234) {
		Cconws("GO mode and result: ");
		diagnostic(mode);
		diagnostic(rc);
		CHECK(rc == 0x1234);
	}
	if (mode == 4 || mode == 104) {
		CHECK(*(unsigned short *)(text + 128) == 0x1234);
		CHECK(Mfree(bp) == 0);
		CHECK(Mfree(old_env) == 0);
	} else {
		CHECK(Mfree(bp) < 0);
		CHECK(Mfree(old_env) < 0);
	}
}
static BASEPAGE *volatile seen;
static void tfork_entry(BASEPAGE *child)
{
	seen = child;
	Pterm(0x152);
}

/* Both launches reuse the same staged image and guest data. */
static _DTA retained_dta, previous_dta;
static int launches;
static void retained_search(BASEPAGE *bp)
{
    (void)bp;
    CHECK(trap_1_wl(0x1a, (long)&retained_dta) == 0);
    CHECK(trap_1_wlw(0x4e, (long)"C:\\*.PRG", 0) == 0);
    if (!launches++) {
        for (unsigned i = 0; i < sizeof(previous_dta); ++i)
            ((unsigned char *)&previous_dta)[i] = ((unsigned char *)&retained_dta)[i];
    } else {
        CHECK(trap_1_wl(0x1a, (long)&previous_dta) == 0);
        CHECK(trap_1_w(0x4f) == TOS_ENMFIL);
        CHECK(trap_1_wl(0x1a, (long)&retained_dta) == 0);
        CHECK(trap_1_w(0x4f) == 0);
    }
    Pterm(27);
}

/* These children start at their raw Pclone entry, without a new CRT or
 * OrthoTOS launch. Both still execute the original trap instructions. */
static _DTA parent_selection, child_selection;
static long inherited_dir;
static char child_entry[260];
static void clone_context(void *expected)
{
    if (trap_1_w(0x2f) != (long)expected) Pterm(11);
    if (trap_1_wl(0x1a, (long)&child_selection) ||
        trap_1_w(0x2f) != (long)&child_selection) Pterm(12);
    if (trap_1_w(0x4f) != -49) Pterm(13);
    if (!expected && trap_1_wwll(0x129, sizeof(child_entry), inherited_dir, (long)child_entry))
        Pterm(14);
    Pterm(0);
}

static void test_clone_context(BASEPAGE *bp)
{
    char entry[sizeof(child_entry)];
    char *stack = (char *)Malloc(8192);
    CHECK((long)stack > 0);
    inherited_dir = trap_1_wlw(0x128, (long)"C:\\", 0);
    CHECK(inherited_dir >= 0);
    CHECK(trap_1_wl(0x1a, (long)&parent_selection) == 0);
    for (unsigned mode = 0; mode < 2; mode++) {
        int32_t pid = 0;
        struct ptos_clone_args clone = {
            .flags = CLONE_VM | (mode ? CLONE_COPY_ALL_HANDLES : 0),
            .entry = clone_context, .argument = mode ? 0 : &parent_selection,
            .stack_base = stack, .stack_size = 8192, .child_pid = &pid
        };
        CHECK(trap_1_wll(GEMDOS_PCLONE, &clone, sizeof(clone)) > 0 && pid > 0);
        long status = Pwaitpid(pid, 0, 0);
        CHECK((status >> 16) == pid && !(status & 65535));
        CHECK(trap_1_w(0x2f) == (long)&parent_selection && bp->p_dta == (char *)&parent_selection);
    }
    /* The child consumed its own copy of this explicit directory cursor. */
    CHECK(trap_1_wwll(0x129, sizeof(entry), inherited_dir, (long)entry) == 0);
    for (unsigned i = 0; ; i++) {
        CHECK(i < sizeof(entry) && entry[i] == child_entry[i]);
        if (i >= 4 && !entry[i]) break;
    }
    CHECK(trap_1_wl(0x12b, inherited_dir) == 0);
    CHECK(Mfree(stack) == 0);
    CHECK(trap_1_wl(0x1a, (long)bp->p_cmdlin) == 0);
    Cconws("OrthoTOS raw shared-VM DTA isolation: PASS\r\n");
}

/* Use the original packed trap frames even when built with a newer SDK. */
static void legacy_calls(BASEPAGE *bp)
{
    char entry[260], after[sizeof(entry)];
    XATTR attr;
    long status, cursor;
    /* The same raw calls reach libcmpt only while the handler is installed. */
    ptos_trap_handler handler = Psetunimpl(1, 0);
    CHECK((long)handler > 0);
    CHECK(trap_1_wlw(0x128, (long)"C:\\", 0) == TOS_EINVFN);
    CHECK(trap_1_wwll(0x129, sizeof(entry), 0, (long)entry) == TOS_EINVFN);
    CHECK(trap_1_wl(0x12a, 0) == TOS_EINVFN);
    CHECK(trap_1_wl(0x12b, 0) == TOS_EINVFN);
    CHECK(trap_1_wwllll(0x142, sizeof(entry), 0, (long)entry,
                        (long)&attr, (long)&status) == TOS_EINVFN);
    CHECK(Psetunimpl(1, handler) == 0);
    cursor = trap_1_wlw(0x128, (long)"C:\\", 0);
    CHECK(cursor >= 0);
    CHECK(cursor == (uint16_t)cursor && Fcntl(cursor, 0, F_GETFD) == FD_CLOEXEC);
    CHECK(trap_1_wwll(0x129, 2, cursor, (long)entry) == -64);
    CHECK(trap_1_wwll(0x129, sizeof(entry), cursor, (long)entry) == 0);
    CHECK(entry[4]);
    CHECK(trap_1_wl(0x12a, cursor) == 0);
    for (unsigned i = 0; i < sizeof(after); i++) after[i] = 0x55;
    for (unsigned i = 0; i < sizeof(attr); i++) ((unsigned char *)&attr)[i] = 0xa5;
    status = -1;
    CHECK(trap_1_wwllll(0x142, sizeof(after), cursor, (long)after, (long)&attr, (long)&status) == 0 && status == 0);
    for (unsigned i = 0; ; i++) {
        CHECK(i < sizeof(after) && after[i] == entry[i]);
        if (i >= 4 && !after[i]) break;
    }
    CHECK((attr.st_mode & 0170000) == 0040000 || (attr.st_mode & 0170000) == 0100000);
    CHECK(trap_1_wl(0x12b, cursor) == 0 && trap_1_wl(0x12b, cursor) == -37);
    Cconws("OrthoTOS raw directory traps through libcmpt: PASS\r\n");
    _DTA a, b;
    char name[sizeof(a.dta_name)];
    CHECK(trap_1_w(0x2f) == (long)bp->p_cmdlin);
    /* Fsetdta only selects a pointer. Fsnext consumes the selection. */
    CHECK(trap_1_wl(0x1a, 0) == 0 && trap_1_w(0x2f) == 0);
    CHECK(trap_1_w(0x4f) == TOS_EIMBA);
    CHECK(trap_1_wl(0x1a, (long)&a) == 0 && bp->p_dta == (char *)&a);
    CHECK(trap_1_wlw(0x4e, (long)"C:\\*.PRG", 0) == 0);
    for (unsigned i = 0; i < sizeof(name); i++) name[i] = a.dta_name[i];
    for (unsigned i = 0; i < sizeof(b.dta_buf); i++) b.dta_buf[i] = 0;
    CHECK(trap_1_wl(0x1a, (long)&b) == 0);
    CHECK(trap_1_w(0x4f) == -49);
    CHECK(trap_1_wlw(0x4e, (long)"C:\\RETURN.PRG", 0) == 0);
    CHECK(trap_1_w(0x4f) == -49);
    CHECK(trap_1_wl(0x1a, (long)&a) == 0 && trap_1_w(0x2f) == (long)&a);
    CHECK(trap_1_wl(0x1a, (long)&b) == 0);
    for (unsigned i = 0; i < sizeof(b.dta_buf); i++) b.dta_buf[i] = -1;
    CHECK(trap_1_w(0x4f) == -49);
    for (unsigned i = 0; i < sizeof(b); i++)
        ((unsigned char *)&b)[i] = ((unsigned char *)&a)[i];
    CHECK(trap_1_w(0x4f) == 0 && b.dta_name[0] != name[0]);
    CHECK(trap_1_wl(0x1a, (long)&a) == 0 && a.dta_name[0] == name[0]);
    CHECK(trap_1_w(0x4f) == -49);
    CHECK(trap_1_wl(0x1a, (long)bp->p_cmdlin) == 0);
    long fd = Fopen("C:\\RETURN.PRG", 0);
    CHECK(fd >= 0 && fd < 32);
    unsigned long mask = 1UL << fd;
    struct { long fd; unsigned short events, revents; } pollfd = { fd, 1, 0 };
    CHECK(trap_1_wlll(0x15a, (long)&pollfd, 1, 0) == 1 && (pollfd.revents & 1));
    CHECK(trap_1_wwlll(0x11d, 1, (long)&mask, 0, 0) == 1 && mask == (1UL << fd));
    CHECK(Fclose(fd) == 0);
    Cconws("OrthoTOS raw libcmpt traps: PASS\r\n");
}

static void fork_search(BASEPAGE *bp)
{
    _DTA dta;
    CHECK(trap_1_wl(0x1a, (long)&dta) == 0);
    CHECK(trap_1_wlw(0x4e, (long)"C:\\*.PRG", 0) == 0);
    char first = dta.dta_name[0];
    long pid = Pfork();
#if CONF_WITH_FORK
    CHECK(pid >= 0);
    if (!pid) {
        char byte;
        long fd = Fopen("C:\\RETURN.PRG", 0);
        CHECK(fd >= 0);
        CHECK(trap_1_w(0x2f) == (long)&dta);
        CHECK(trap_1_w(0x4f) == 0 && dta.dta_name[0] != first);
        CHECK(trap_1_wlw(0x4e, (long)"C:\\*.PRG", 0) == 0);
        CHECK(Fread(fd, 1, &byte) == 1 && byte == 0x60);
        CHECK(Fclose(fd) == 0);
        Pterm(0);
    }
    long status = Pwaitpid(pid, 0, 0);
    CHECK((status >> 16) == pid && !(status & 65535));
#else
    CHECK(pid == TOS_EINVFN);
#endif
    CHECK(trap_1_w(0x4f) == 0 && dta.dta_name[0] != first);
    CHECK(trap_1_w(0x4f) == TOS_ENMFIL);
    CHECK(trap_1_wl(0x1a, (long)bp->p_cmdlin) == 0);
#if CONF_WITH_FORK
    Cconws("OrthoTOS raw Pfork wildcard inheritance: PASS\r\n");
#else
    Cconws("OrthoTOS unavailable Pfork preserves wildcard search: PASS\r\n");
#endif
}

/* A staged PRG starts with a fresh Fsfirst registry, including when
 * the parent retains a large set of independent file descriptions. */
static void file_pressure_search(BASEPAGE *bp)
{
    short files[128];
    unsigned count = 0;
    _DTA dta;
    long fd;
    CHECK(trap_1_wl(0x1a, (long)&dta) == 0);
    CHECK(trap_1_wlw(0x4e, (long)"C:\\*.PRG", 0) == 0);
    char first = dta.dta_name[0];
    while (count < sizeof(files) / sizeof(*files) &&
           (fd = Fopen("C:\\RETURN.PRG", 0)) >= 0) {
        files[count++] = fd;
    }
    CHECK(count > 0 && (count == sizeof(files) / sizeof(*files) || fd == TOS_ENHNDL));
    stage(5, 4);
    stage(7, 6);
    while (count) CHECK(Fclose(files[--count]) == 0);
    CHECK(trap_1_w(0x4f) == 0 && dta.dta_name[0] != first);
    CHECK(trap_1_w(0x4f) == TOS_ENMFIL);
    CHECK(trap_1_wl(0x1a, (long)bp->p_cmdlin) == 0);
    Cconws("OrthoTOS staged Pexec with descriptor pressure and active Fsfirst: PASS\r\n");
}

void graphics_test(void);
#ifdef ORTHO_AES_TEST
void graphics_child_aes(int accessory);
#endif

void staged_test(BASEPAGE *bp, BASEPAGE *entry_basepage)
{
	unsigned long stack;
	__asm__ volatile ("move.l %%sp,%0" : "=r"(stack));
	CHECK(stack > (unsigned long)bp && stack < (unsigned long)bp->p_hitpa);
	if (bp->p_cmdlin[0] == 127) {
		static const char vector_env[] = "KEY=two words\0FLAG=\0ARGV=NULL:1\0"
			"custom name\0 \0two words\0literal\"quote\0";
		for (unsigned i = 0; i < sizeof(vector_env); i++)
			CHECK(bp->p_env[i] == vector_env[i]);
		Pterm(77);
	}
#if CONF_WITH_EXEC_REPLACE
	if (bp->p_cmdlin[0] == 9 && (bp->p_cmdlin[1] == 'R' || bp->p_cmdlin[1] == 'W'))
		Pterm(replacement_exit(bp->p_cmdlin + 1));
	if (bp->p_cmdlin[0] == 3 && bp->p_cmdlin[1] == 'R' &&
	    bp->p_cmdlin[2] == 'E' && bp->p_cmdlin[3] == 'P') {
		replace_image(staged_path, 'R');
		CHECK(0);
	}
#if CONF_WITH_FORK
	if (bp->p_cmdlin[0] == 3 && bp->p_cmdlin[1] == 'V' &&
	    bp->p_cmdlin[2] == 'F' && bp->p_cmdlin[3] == 'L')
		Pterm(vfork_replace(vectors_path));
#endif
	if (bp->p_cmdlin[0] == 3 && bp->p_cmdlin[1] == 'B' &&
	    bp->p_cmdlin[2] == 'A' && bp->p_cmdlin[3] == 'D') {
		trap_1_wwlll(GEMDOS_PEXECVE, 200, staged_path, vector_argv, invalid_prg_env);
		CHECK(0); /* Returning means the original image survived. */
	}
#endif
	if (bp->p_cmdlin[0] == 3 && bp->p_cmdlin[1] == 'E' &&
	    bp->p_cmdlin[2] == 'X' && bp->p_cmdlin[3] == 'V')
		replace_with_vectors();
	if (bp->p_cmdlin[0] == 7) {
		static const char compact_tail[128] = "\007one two";
		static const char compact_env[] = "KEY=two words\0FLAG=\0";
		for (unsigned i = 0; i < sizeof(compact_tail); i++)
			CHECK(bp->p_cmdlin[i] == compact_tail[i]);
		for (unsigned i = 0; i < sizeof(compact_env); i++)
			CHECK(bp->p_env[i] == compact_env[i]);
		Pterm(81);
	}
#ifdef ORTHO_AES_TEST
	if (bp->p_cmdlin[0] == 4 && bp->p_cmdlin[1] == 'A' && bp->p_cmdlin[2] == 'E' &&
		bp->p_cmdlin[3] == 'S' && (bp->p_cmdlin[4] == 'C' || bp->p_cmdlin[4] == 'A')) {
		int accessory = bp->p_cmdlin[4] == 'A';
		CHECK(entry_basepage == (accessory ? bp : NULL));
		graphics_child_aes(accessory);
	}
#else
	(void)entry_basepage;
#endif
	const unsigned char *const *keys = Keytbl(-1, -1, -1);
	CHECK((long)keys > 0);
	CHECK(keys[0][0x1e] == 'a' && keys[1][0x1e] == 'A' && keys[2][0x1e] == 'A');
	CHECK(keys[1][2] == '!' && keys[2][2] == '1');
	CHECK(Keytbl(-2, -3, -4) == keys);
	CHECK(keys[0][0x1e] == 'a' && keys[1][2] == '!');
	CHECK(trap_14_w(0x7fff) == 0x7fff);
	Cconws("OrthoTOS read-only XBIOS Keytbl: PASS\r\n");
	ptos_trap_handler virtual_handler = Psetunimpl(PTOS_TRAP_VIRTUAL_SUPER, 0);
	CHECK((long)virtual_handler > 0);
	CHECK(Super(1L) == 0 && Super(0L) == TOS_EACCDN);
	CHECK(Supexec(virtual_super_callback) == TOS_EACCDN);
	CHECK(Psetunimpl(PTOS_TRAP_VIRTUAL_SUPER, virtual_handler) == 0);
	CHECK(!virtual_super_test());
	CHECK(Supexec(staged_trap_span) == 1);
	Cconws("ParaTOS virtual supervisor and external FPU probe: PASS\r\n");
	/* Socket traps are implemented in GEMDOS. The native PRG calls
	 * directly, with no redirection through OrthoTOS's fallback hook. */
	int sockets = test_socket_traps();
	if (sockets) {
		static char error[] = "OrthoTOS FreeMiNT socket ABI check: 00\r\n";

		error[sizeof(error) - 5] = sockets >= 10 ? '1' : '0';
		error[sizeof(error) - 4] = '0' + (sockets >= 10 ? sockets - 10 : sockets);
		Cconws(error);
	}
	CHECK(!sockets);
	Cconws("OrthoTOS native FreeMiNT socket ABI: PASS\r\n");
	graphics_test();
	legacy_calls(bp);
	fork_search(bp);
	test_clone_context(bp);
	tail[126] = '!';
	file_pressure_search(bp);
	CHECK(bp->p_cmdlin[126] == '?');
	CHECK(Mshrink(bp->p_env, 1) < 0);
	CHECK(Pexec(3, "C:\\ABSENT.PRG", tail, env) < 0);
	BASEPAGE *loaded = (BASEPAGE *)Pexec(3, "C:\\RETURN.PRG", tail, env);
	CHECK((long)loaded > 0 && loaded->p_tbase == (char *)(loaded + 1));
	CHECK(Pexec(4, 0, loaded, 0) == 0x1234);
	CHECK(Mfree(loaded->p_env) == 0);
	CHECK(Mfree(loaded) == 0);
	BASEPAGE *invalid = (BASEPAGE *)Pexec(5, 0, tail, env);
	CHECK((long)invalid > 0);
	CHECK(Pexec(6, 0, invalid, 0) < 0);
	CHECK(Mfree(invalid->p_env) == 0 && Mfree(invalid) == 0);
	CHECK(Pexec(200, "C:\\ABSENT.PRG", tail, env) < 0);
	for (int create = 5; create <= 7; create += 2) {
		BASEPAGE *shared = (BASEPAGE *)Pexec(create, 0, tail, env);
		CHECK((long)shared > 0);
		CHECK(Pexec(4, 0, shared, 0) == TOS_EIMBA);
		CHECK(Pexec(104, 0, shared, 0) == TOS_EIMBA);
		shared->p_tbase = (char *)0x80000000UL;
		CHECK(Pexec(104, 0, shared, 0) == TOS_EIMBA);
		seen = 0;
		shared->p_tbase = (char *)tfork_entry;
		if (create == 5) {
			CHECK(Pexec(4, 0, shared, 0) == 0x152);
			shared->p_tbase = (char *)retained_search;
			CHECK(Pexec(4, 0, shared, 0) == 27);
			CHECK(Pexec(4, 0, shared, 0) == 27 && launches == 2);
		} else {
			long child = Pexec(104, 0, shared, 0);
			CHECK(child > 0 && (Pwaitpid(child, 0, 0) & 255) == 0x52);
		}
		CHECK(seen == shared);
		CHECK(Mfree(shared->p_env) == 0 && Mfree(shared) == 0);
	}
	CHECK(Pexec(0x8005, 0, tail, env) == -32);
	stage(5, 4);
	stage(7, 104);
	stage(7, 6);
	stage(5, 106);
	test_path_vectors();
	CHECK(Pexec(0, "C:\\RETURN.PRG", tail, env) == 0x1234);
	long pid = Pexec(100, "C:\\RETURN.PRG", tail, env);
	CHECK(pid > 0 && (Pwaitpid(pid, 0, 0) & 255) == 0x34);
	tail[126] = 'P';
	*(unsigned short *)(tail + 120) = (unsigned short)Pgetpid();
	Cconws("OrthoTOS native staged Pexec: PASS\r\n");
	Pexec(200, "C:\\RETURN.PRG", tail, env);
	Pterm(1);
}
