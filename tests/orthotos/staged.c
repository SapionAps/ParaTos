/* A classic PRG using only the historical GEMDOS bindings. No runtime
 * helper participates in these calls or in the child entry convention. */
#include <mint/osbind.h>
#include <mint/mintbind.h>
#include <mint/basepage.h>
#include "../../tos_errors.h"
#define STR_(n) #n
#define STR(n) STR_(n)
#define CHECK(expr) do { if (!(expr)) { Cconws("OrthoTOS Pexec FAIL line " STR(__LINE__) "\r\n"); Pterm(1); } } while (0)
extern const unsigned char child_code[], child_end[];
__asm__(".text\n"
	"child_code:\n"
	" move.l 4(%sp),%a1\n"
	" move.l %sp,%d0\n"
	" add.l #0x28,%d0\n"
	" cmp.l 4(%a1),%d0\n"
	" bne.s 1f\n"
	" cmpa.l #0,%a0\n"
	" bne.s 1f\n"
	" move.l %a1,%a2\n"
	" lea 2048(%a2),%sp\n" /* hand off the initial stack before shrinking */
	" move.l #4096,-(%sp)\n"
	" move.l %a2,-(%sp)\n"
	" clr.w -(%sp)\n"
	" move.w #0x4a,-(%sp)\n"
	" trap #1\n"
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
static void diagnostic(unsigned long value)
{
	static const char digits[] = "0123456789abcdef";
	char out[10]; out[8] = ' '; out[9] = 0;
	for (int i = 7; i >= 0; --i) { out[i] = digits[value & 15]; value >>= 4; }
	Cconws(out);
}
static char tail[128];
static char env[] = "X=staged\0";
static void stage(int create, int mode)
{
	BASEPAGE *bp = (BASEPAGE *)Pexec(create, (void *)(create == 7 ? 0x7 : 0), tail, env);
	CHECK((long)bp > 0);
	CHECK(bp->p_reserved == (char *)(create == 7 ? 7 : 0));
	char *old_env = bp->p_env;
	CHECK(old_env && old_env[0] == 'X');
	CHECK(bp->p_cmdlin[126] == '!');
	CHECK(Mshrink(bp, 8192) == 0);
	unsigned char *text = (unsigned char *)(bp + 1);
	for (int i = 0; i < child_end - child_code; ++i) text[i] = child_code[i];
	bp->p_tbase = (char *)text;
	bp->p_tlen = child_end - child_code;
	if (mode == 104) text[130] = 1;
	long rc = Pexec(mode, 0, bp, 0);
	if (mode >= 100) {
		CHECK(rc > 0);
		if (mode == 104) {
			CHECK(Mfree(bp) < 0 && Mfree(old_env) < 0);
			CHECK(Mshrink(bp, 512) < 0);
			CHECK(Pexec(104, 0, bp, 0) < 0);
			text[130] = 0;
		}
		rc = Pwaitpid(rc, 0, 0);
		CHECK(rc > 0 && (rc & 0xff) == 0x34);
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

void staged_test(BASEPAGE *bp)
{
	tail[126] = '!';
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
	CHECK(Pexec(0, "C:\\RETURN.PRG", tail, env) == 0x1234);
	long pid = Pexec(100, "C:\\RETURN.PRG", tail, env);
	CHECK(pid > 0 && (Pwaitpid(pid, 0, 0) & 255) == 0x34);
	tail[126] = 'P';
	*(unsigned short *)(tail + 120) = (unsigned short)Pgetpid();
	Cconws("OrthoTOS native staged Pexec: PASS\r\n");
	Pexec(200, "C:\\RETURN.PRG", tail, env);
	Pterm(1);
}
