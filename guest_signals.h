#pragma once
#include <stdint.h>

enum {
	GUEST_NSIG = 32, GUEST_SIGKILL = 9, GUEST_SIGSTOP = 17,
	GUEST_SIGPIPE = 13, GUEST_SIGCHLD = 20,
	GUEST_SA_NOCLDSTOP = 1, GUEST_SA_NODEFER = 0x10,
	GUEST_SA_RESETHAND = 0x8000
};

typedef struct guest_signal_action {
	uint32_t handler, mask;
	uint16_t flags;
} guest_signal_action;

typedef struct guest_signals {
	guest_signal_action actions[GUEST_NSIG];
	struct guest_signal_frame *frame;
	unsigned int depth;
} guest_signals;

typedef struct guest_signal_ops {
	int (*range)(uint32_t, uint32_t);
	int32_t (*install)(int, const guest_signal_action *);
	int32_t (*mask)(uint32_t);
} guest_signal_ops;

int32_t guest_signal_set(guest_signals *, const guest_signal_ops *,
	int16_t signal, uint32_t handler);
int32_t guest_signal_action_call(guest_signals *, const guest_signal_ops *,
	int16_t signal, uint32_t input, uint32_t output);
int guest_signal_deliver(guest_signals *, const guest_signal_ops *, int signal, uint32_t mask);
int guest_signal_return(guest_signals *, const guest_signal_ops *);
void guest_signal_discard(guest_signals *);
