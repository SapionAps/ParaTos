#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mint/osbind.h>

int main(int argc, char **argv)
{
	if (argc == 3) {
#ifdef PTOS_TEST_CLONED_GUESTS
		/* A cloned task starts with its own empty cursor registry. An
		 * inherited native descriptor would therefore be visible here. */
		if (Fdup((short)atoi(argv[1])) != -37) return 6;
#endif
		char byte;
		if (Fread((short)atoi(argv[2]), 1, &byte) != 1 || byte != '1') return 7;
		return 32;
	}
	_DTA dta;
	Fsetdta(&dta);
	if (Fsfirst("C:/FSCOMP/A.TXT", 0) || strcmp(dta.dta_name, "A.TXT") || dta.dta_size != 7) return 1;
	if (Fsnext() != -49L) return 2;
	/* Leave each cursor open on the second match. The owner teardown
	 * must close all of them while preserving the parent's position. */
	_DTA unfinished[12];
	for (unsigned int i = 0; i < 12; i++) {
		Fsetdta(&unfinished[i]);
		if (Fsfirst("C:/FSCOMP/*.TXT", 0)) return 3;
	}
	for (unsigned int i = 0; i < 12; i++) {
		Fsetdta(&unfinished[i]);
		if (Fsnext()) return 4;
	}
	return 31;
}
