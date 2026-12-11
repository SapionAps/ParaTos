#pragma once
#include <stdint.h>
#include <stddef.h>
#include "ops.h"
#include "../../guest_launch.h"

/* Shared native-call API; native.c delegates to arm/ or x32/. Core tests
 * replace this boundary without issuing host traps. */
int32_t ptos_call(uint16_t function, intptr_t a, intptr_t b, intptr_t c, intptr_t d);
int32_t ptos_bios_call(uint16_t function, int16_t device, int16_t value);
int32_t ptos_map(uint32_t address, uint32_t length);
int32_t ptos_unmap(uint32_t address, uint32_t length);
#define PTOS_GUEST_ENV_MAX 32766u
#define PTOS_PATH_MAX 1024u

int32_t ptos_set_executable(const char *path);
int32_t ptos_absolute_path(const char *path, char *absolute, size_t capacity);
int32_t ptos_is_prg(const char *path);

#define PTOS_NATIVE_BASE 0x41000000u
#define PTOS_RAM_START   0x00010000u
#define PTOS_RAM_END     0x01000000u
#define PTOS_PAGE_BYTES  4096u
/* C callbacks may pass supervisor-stack buffers to native syscalls. Keep
 * that stack in identity-mapped RAM, reserved below the guest heap. */
#define PTOS_SUPER_STACK_BYTES 0x00010000u
#define PTOS_SUPER_STACK_END (PTOS_RAM_START + PTOS_SUPER_STACK_BYTES)
#ifdef PARATOS_NATIVE_AES
/* Classic callbacks use a separate guest stack, preserving live data below
 * the caller's A7. The task slot tracks the native supervisor stack slot. */
#define PTOS_AES_CALLBACK_STACK_BYTES 8192u
#define PTOS_AES_CALLBACK_GUARD_BYTES PTOS_PAGE_BYTES
#define PTOS_AES_CALLBACK_SLOT_BYTES (PTOS_AES_CALLBACK_GUARD_BYTES + PTOS_AES_CALLBACK_STACK_BYTES)
#define PTOS_AES_CALLBACK_NESTING 4u
#define PTOS_AES_CALLBACK_ARENA_BYTES (16u * PTOS_AES_CALLBACK_NESTING * PTOS_AES_CALLBACK_SLOT_BYTES)
#else
#define PTOS_AES_CALLBACK_ARENA_BYTES 0u
#endif
#define PTOS_ALLOC_START (PTOS_SUPER_STACK_END + PTOS_AES_CALLBACK_ARENA_BYTES)

#define PTOS_ENOSYS (-32)
#define PTOS_EINVAL (-25)
#define PTOS_ENHNDL (-35)
#define PTOS_EIHNDL (-37)
#define PTOS_ENSMEM (-39)
#define PTOS_EIMBA  (-40)
#define PTOS_ENMFIL (-49)
#define PTOS_ERANGE (-64)
#define PTOS_EPLFMT (-66)

_Noreturn void ptos_fault(uint32_t address, const char *reason);
