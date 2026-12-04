#include <stdlib.h>
#include <string.h>
#include <mint/cmpt.h>
#include <mint/mintbind.h>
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
	if (record->active) record->fd = search->cursor.handle & PTOS_DIR_FDMASK;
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

int32_t ptos_native_dir_open(const char *path, int16_t mode, int16_t *fd)
{
	long token = cmpt_dopendir(path, mode);
	if (token >= 0) *fd = token & PTOS_DIR_FDMASK;
	return token;
}

int32_t ptos_native_dir_close(int32_t handle)
{
	return cmpt_dclosedir(handle);
}

int32_t ptos_native_dir_rewind(int32_t handle)
{
	return cmpt_drewinddir(handle);
}

int32_t ptos_native_dir_read(int16_t size, int32_t handle, void *record,
	ptos_native_xattr *metadata, int32_t *status)
{
	if (!metadata) return cmpt_dreaddir(size, handle, record);

	XATTR attr;
	long xret;
	long result = cmpt_dxreaddir(size, handle, record, &attr, &xret);
	if (!result) {
		_Static_assert(sizeof(attr) == sizeof(*metadata), "native XATTR representation");
		if (!xret) memcpy(metadata, &attr, sizeof(attr));
		*status = xret;
	}
	return result;
}
