#pragma once

#include <mint/osbind.h>
#include "../../tos_errors.h"

static volatile unsigned long virtual_super_value;
static unsigned long virtual_super_stack[256];
static unsigned long virtual_vectors[3];
static unsigned long virtual_cookies[] = {0x5f435055, 42, 0, 2};

static long virtual_super_callback(void)
{
	unsigned short sr;
	__asm__ volatile ("move.w %%sr,%0" : "=d"(sr));
	if (!(sr & 0x2000) || Super(1L) != -1) return -1;
	virtual_super_value++;
	return 23;
}

static long virtual_bus_probe_at(unsigned long *vector)
{
	long missing;
	/* A legacy external FPU probe can discard the virtual processor frame
	 * using the SP it saved before touching the missing device. */
	__asm__ volatile (
		"move.l (%1),%%d1\n\t"
		"lea 1f(%%pc),%%a0\n\t"
		"move.l %%a0,(%1)\n\t"
		"move.l %%sp,%%a1\n\t"
		"move.w #3,0xfffffa42\n\t"
		"moveq #0,%0\n\t"
		"bra.s 2f\n"
		"1: move.l %%a1,%%sp\n\t"
		"moveq #1,%0\n"
		"2: move.l %%d1,(%1)"
		: "=&d"(missing) : "a"(vector) : "d1", "a0", "a1", "cc", "memory");
	return missing;
}

static long virtual_bus_probe(void)
{
	return virtual_bus_probe_at((unsigned long *)8L);
}

static long virtual_install_vbr(void)
{
	unsigned long previous;
	/* MOVEC is a 68020 guest instruction. The classic fixtures target 68000. */
	__asm__ volatile ("move.l %1,%%d0\n\t"
		".word 0x4e7a,0x1801,0x4e7b,0x0801\n\t" /* vbr,d1; d0,vbr */
		"move.l %%d1,%0"
		: "=d"(previous) : "a"(virtual_vectors) : "d0", "d1", "cc", "memory");
	return previous;
}

static long virtual_relocated_bus_probe(void)
{
	unsigned long vbr;
	__asm__ volatile (".word 0x4e7a,0x1801\n\tmove.l %%d1,%0" /* vbr,d1 */
		: "=d"(vbr) : : "d1", "cc", "memory");
	long missing = vbr == (unsigned long)virtual_vectors ? virtual_bus_probe_at(virtual_vectors + 2) : 0;
	__asm__ volatile ("moveq #0,%%d1\n\t.word 0x4e7b,0x1801" /* d1,vbr */
		: : : "d1", "cc", "memory");
	return missing;
}

static long virtual_cookie_test(void)
{
	const unsigned long jar_address = 0x5a0;
	const unsigned long cpu = 0x5f435055;
	volatile unsigned long *slot = (volatile unsigned long *)jar_address;
	unsigned long original = (unsigned long)Setexc(jar_address / 4, (void *)-1L);
	unsigned long value = 0;
	if (!original || original != *slot || Ssystem(S_GETCOOKIE, cpu, &value) || value != 20)
		return 0;
	if (Ssystem(S_SETLVAL, jar_address, virtual_cookies) || *slot != (unsigned long)virtual_cookies)
		return 0;
	long ok = Ssystem(S_GETLVAL, jar_address, 0L) == (long)virtual_cookies &&
		Ssystem(S_GETCOOKIE, cpu, &value) == 0 && value == 42;
	return (unsigned long)Setexc(jar_address / 4, (void *)original) == (unsigned long)virtual_cookies && ok;
}

static int virtual_user_cookie_test(void)
{
	const unsigned long jar_vector = 0x5a0 / 4;
	unsigned long original = (unsigned long)Setexc(jar_vector, (void *)virtual_cookies);
	unsigned long value = 0;
	int ok = original && Ssystem(S_GETCOOKIE, 0x5f435055L, &value) == 0 && value == 42 &&
		Ssystem(S_INQUIRE, 0x10000L | S_GETCOOKIE, 0L) == 0 &&
		Ssystem(S_INQUIRE, 0x10000L | S_SETCOOKIE, 0L) == TOS_ENOSYS;
	return (unsigned long)Setexc(jar_vector, (void *)original) == (unsigned long)virtual_cookies && ok;
}

static int virtual_alternate_stack(void)
{
	unsigned long *top = virtual_super_stack + 256;
	unsigned long match;
	__asm__ volatile (
		"move.l %%sp,%%a2\n\t"
		"move.l %1,-(%%sp)\n\t"
		"move.w #0x20,-(%%sp)\n\t"
		"trap #1\n\t"
		"moveq #0,%0\n\t"
		"cmpa.l %1,%%sp\n\t"
		"bne.s 1f\n\t"
		"moveq #1,%0\n"
		"1: move.l %%a2,%%sp\n\t"
		"move.l %%d0,-(%%sp)\n\t"
		"move.w #0x20,-(%%sp)\n\t"
		"trap #1\n\t"
		"lea 6(%%sp),%%sp"
		: "=&d"(match) : "a"(top) : "d0", "a2", "cc", "memory");
	return match && Super(1L) == 0;
}

static int virtual_preserves_caller(void)
{
	long result;
	register unsigned long saved __asm__("d2") = 0x17a28b3c;
	__asm__ volatile (
		"move.l %2,-(%%sp)\n\t"
		"move.w #38,-(%%sp)\n\t"
		"move.w #0x15,%%ccr\n\t"
		"trap #14\n\t"
		"bcs.s 1f\n\t"
		"moveq #-1,%%d0\n"
		"1: move.l %%d0,%0\n\t"
		"lea 6(%%sp),%%sp"
		: "=&d"(result), "+r"(saved)
		: "a"(virtual_super_callback) : "d0", "d1", "a0", "a1", "cc", "memory");
	return result == 23 && saved == 0x17a28b3c;
}

static int virtual_super_test(void)
{
	if (Super(1L) != 0 || Super(3L) != TOS_EIMBA ||
		Supexec((long (*)(void))1L) != TOS_EIMBA) return 1;
	void (*vector)(void) = Setexc(2, (void *)-1L);
	if (Supexec(virtual_bus_probe) != 1 || Setexc(2, (void *)-1L) != vector) return 2;
	for (unsigned int i = 0; i < 3; i++) {
		unsigned long before = virtual_super_value;
		long cookie = Super(0L);
		unsigned short sr;
		__asm__ volatile ("move.w %%sr,%0" : "=d"(sr));
		long query = Super(1L);
		long nested = Supexec(virtual_super_callback);
		Super(cookie);
		if (!(sr & 0x2000) || query != -1 || nested != 23 || Super(1L) != 0 ||
			virtual_super_value != before + 1)
			return 3;
		if (Supexec(virtual_super_callback) != 23 || Super(1L) != 0 ||
			virtual_super_value != before + 2)
			return 4;
	}
	if (!virtual_alternate_stack()) return 5;
	if (!virtual_preserves_caller()) return 6;
	if (Supexec(virtual_install_vbr) != 0 || Supexec(virtual_relocated_bus_probe) != 1) return 7;
	if (Supexec(virtual_cookie_test) != 1) return 8;
	if (!virtual_user_cookie_test()) return 9;
	return 0;
}
