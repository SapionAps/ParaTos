#pragma once

#include <mint/osbind.h>
#include "../../tos_errors.h"

static volatile unsigned long virtual_super_value;
static unsigned long virtual_super_stack[256];

static long virtual_super_callback(void)
{
	unsigned short sr;
	__asm__ volatile ("move.w %%sr,%0" : "=d"(sr));
	if (!(sr & 0x2000) || Super(1L) != -1) return -1;
	virtual_super_value++;
	return 23;
}

static long virtual_bus_probe(void)
{
	long missing;
	/* A legacy external FPU probe can discard the virtual processor frame
	 * using the SP it saved before touching the missing device. */
	__asm__ volatile (
		"move.l 8.w,%%d1\n\t"
		"lea 1f(%%pc),%%a0\n\t"
		"move.l %%a0,8.w\n\t"
		"move.l %%sp,%%a1\n\t"
		"move.w #3,0xfffffa42\n\t"
		"moveq #0,%0\n\t"
		"bra.s 2f\n"
		"1: move.l %%a1,%%sp\n\t"
		"moveq #1,%0\n"
		"2: move.l %%d1,8.w"
		: "=&d"(missing) : : "d1", "a0", "a1", "cc", "memory");
	return missing;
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
	return 0;
}
