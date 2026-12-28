#pragma once
#include <stdint.h>
#include "host.h"

/* Native pTOS Pclone v1, introduced by pTOS PR #903. Pointers use the
 * caller's ILP32 ABI, including x32. TLS is reserved and must be NULL. */
enum { PTOS_CLONE_VM = 1, PTOS_CLONE_COPY_CWD = 8, PTOS_CLONE_COPY_ALL_HANDLES = 16 };
typedef struct ptos_clone_args {
	uint32_t flags;
	void (*entry)(void *);
	void *argument;
	void *stack_base;
	uint32_t stack_size;
	void *tls;
	int32_t *child_tid;
	int32_t *child_pid;
} ptos_clone_args;

typedef struct ptos_directories {
	int32_t drive;
	uint32_t directories;
	char cwd[32][129];
} ptos_directories;

#ifdef PARATOS_NATIVE_AES
typedef struct ptos_stack_range {
	uint32_t bottom, top;
} ptos_stack_range;
#endif

#include "../../guest_supervisor.h"

typedef struct ptos_super_state {
	struct {
		struct guest_supervisor_frame cpu;
#ifdef PARATOS_NATIVE_AES
		ptos_stack_range callback_stack;
#endif
	} frames[GUEST_SUPER_DEPTH];
#ifdef PARATOS_NATIVE_AES
	ptos_stack_range callback_stack;
#endif
	unsigned int depth, floor;
} ptos_super_state;

typedef struct ptos_clone_streams ptos_clone_streams;
int32_t ptos_clone_streams_prepare(uint32_t bp, ptos_clone_streams **out);
int32_t ptos_clone_streams_install(const ptos_clone_streams *streams);

int32_t ptos_save_directories(ptos_directories *dirs);
int32_t ptos_restore_directories(const ptos_directories *dirs);
int32_t ptos_task_directories(uint32_t bp, ptos_directories *dirs);
void ptos_use_super_state(ptos_super_state *state, uint32_t stack);
int ptos_in_overlay(void);

#ifdef PARATOS_NATIVE_AES
void ptos_task_aes_wait(void (*operation)(void *), void *argument);
void *ptos_task_aes_owner(void);
int16_t ptos_task_aes_userdef(void *owner, uint32_t image, uint32_t code,
                             const void *parmblock, int16_t state, int16_t *interrupted);
uint32_t ptos_task_aes_next_stack_top(const void *owner);
int16_t ptos_task_aes_call(void *owner, uint32_t image, uint32_t code,
                            const void *args, uint32_t bytes, uint32_t stack_limit, int16_t *interrupted);
int ptos_task_aes_callback_return(void);
int ptos_task_aes_in_callback(void);
void ptos_task_aes_check_span(uint32_t address, unsigned width);
void ptos_task_aes_check_sp(void);
void ptos_task_aes_super_stack(uint32_t sp);
uint32_t ptos_task_aes_stack_top_for(const void *owner, unsigned index);
uint32_t ptos_task_aes_stack_bytes(const void *owner, uint32_t address);
int ptos_task_aes_finish_callback(void);
_Noreturn void ptos_task_aes_terminate(uint16_t status);
#endif
int ptos_defer_trap(void (*dispatch)(void));
int32_t ptos_task_go(uint32_t bp, int take_ownership, int asynchronous);
int ptos_task_active_image(uint32_t bp);
int ptos_task_active_environment(uint32_t address);
int32_t ptos_task_wait(int16_t pid, int16_t flags, uint32_t usage);
int32_t ptos_task_fork(uint16_t fn);
int32_t ptos_task_exec(uint16_t mode, const char *path, char *const argv[], char *const envp[]);
void ptos_task_yield(void);
int32_t ptos_task_io(uint16_t fn, intptr_t a, intptr_t b, intptr_t c, void *buffer);
int32_t ptos_task_socket_io(uint16_t fn, intptr_t a, intptr_t b, intptr_t c,
	intptr_t d, intptr_t e, intptr_t f, void *buffer);
int32_t ptos_task_io4(uint16_t fn, intptr_t a, intptr_t b, intptr_t c, intptr_t d, void *buffer);
int32_t ptos_task_bios_io(uint16_t fn, uint16_t device, uint16_t value);
