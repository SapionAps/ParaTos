#pragma once
#include "../../guest_signals.h"

void ptos_signal_bind(guest_signals *state, int32_t pid);
void ptos_signal_reset_child(void);
void ptos_signal_forget(int32_t pid);
void ptos_signal_deliver(void);
int32_t ptos_signal_call(uint16_t fn, int32_t a, uint32_t b, uint32_t c);
