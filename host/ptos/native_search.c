#include <stdlib.h>
#include <string.h>
#include <mint/dossearch.h>
#include "filesystem.h"

typedef struct {
	ptos_search_record guest;
	mint_dos_search cursor;
} native_search;

ptos_search_record *ptos_search_new(void)
{
	return calloc(1, sizeof(native_search));
}

int32_t ptos_search_read(ptos_search_record *record, ptos_native_dta *out,
	const char *path, uint16_t attribute, int first)
{
	native_search *search = (native_search *)record;
	_DTA result;
	long status = first ? mint_dos_first(&search->cursor, &result, path, attribute) :
		mint_dos_next(&search->cursor, &result);
	record->active = search->cursor.active;
	if (!status) {
		out->attribute = result.dta_attribute;
		out->time = result.dta_time;
		out->date = result.dta_date;
		out->size = result.dta_size;
		strcpy(out->name, result.dta_name);
	}
	return status;
}

void ptos_search_close(ptos_search_record *record)
{
	native_search *search = (native_search *)record;
	mint_dos_close(&search->cursor);
}
