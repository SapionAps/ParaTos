#pragma once
#include <stdint.h>

/* pTOS ARM/x32 native layouts. Guest offsets are explicitly marshalled. */
typedef struct ptos_native_dta {
	uint8_t reserved[21], attribute;
	uint16_t time, date;
	uint32_t size;
	char name[14];
} ptos_native_dta;

typedef struct ptos_native_xattr {
	uint16_t mode;
	uint32_t index;
	uint16_t dev, rdev, nlink, uid, gid;
	int32_t size, blksize, blocks;
	struct { uint16_t time, date; } stamp[3];
	uint16_t attribute, reserved1;
	uint32_t reserved2[2];
} ptos_native_xattr;

/* Native Fstat64 and Ffstat64 use the FreeMiNT field offsets in host byte order. */
typedef struct __attribute__((packed, aligned(2))) {
	int64_t seconds;
	uint32_t nanoseconds;
} ptos_native_stat_time;

typedef struct __attribute__((packed, aligned(2))) {
	int64_t device;
	uint32_t inode, mode, links, uid, gid;
	int64_t special_device;
	ptos_native_stat_time access, modification, change;
	int64_t size, blocks;
	uint32_t block_size, flags, generation;
	int32_t reserved[7];
} ptos_native_stat64;

int32_t ptos_native_dir_open(const char *path, int16_t mode);
int32_t ptos_native_dir_close(int32_t handle);
int32_t ptos_native_dir_rewind(int32_t handle);
int32_t ptos_native_dir_read(int16_t size, int32_t handle, void *record,
	ptos_native_xattr *metadata, int32_t *status);

/* The native adapter appends its owned directory cursor to this record. */
typedef struct ptos_search_record {
	struct ptos_search_record *next;
	uint32_t owner, address;
	uint64_t cookie;
	int active;
	int32_t fd;  /* native backing while the search is active */
} ptos_search_record;

ptos_search_record *ptos_search_new(void);
int32_t ptos_search_read(ptos_search_record *, ptos_native_dta *, const char *, uint16_t, int);
void ptos_search_close(ptos_search_record *);

typedef struct ptos_search_state {
	ptos_search_record *searches;
	struct directory_handle *directories;
} ptos_search_state;

int32_t ptos_search(uint16_t function, const char *path, uint16_t attribute);
int ptos_filesystem_private_fd(int32_t fd);
int32_t ptos_directory_open(const char *path, int16_t mode);
int32_t ptos_directory_control(uint16_t fn, int32_t handle);
int32_t ptos_directory_read(uint16_t fn, int16_t size, int32_t handle,
	uint32_t buffer, uint32_t attribute, uint32_t status);
int32_t ptos_disk_free(uint32_t buffer, uint16_t drive);
int32_t ptos_xattr(uint16_t flag, const char *path, uint32_t buffer);
int32_t ptos_stat_path(uint16_t flag, const char *path, uint32_t buffer);
int32_t ptos_stat_fd(int16_t fd, uint32_t buffer);
void ptos_filesystem_drop(uint32_t owner);
void ptos_filesystem_cleanup(void);
void ptos_filesystem_select(ptos_search_state *state);
void ptos_filesystem_retire(ptos_search_state *state);
void ptos_filesystem_fork_child(void);
