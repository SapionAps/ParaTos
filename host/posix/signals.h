#pragma once

int PosixSignalNumber(int native);
int PosixSignalReturn(void);
int PosixSignalPending(void);
int PosixSignalInit(void);
void PosixSignalPollWake(int fd);
void PosixSignalDeliver(void);
void PosixSignalDeliverAfterPause(int32_t mask);
void PosixSignalFork(void);
void PosixSignalExec(void);
void PosixSignalCleanup(void);
