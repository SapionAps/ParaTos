#pragma once
#include <sys/types.h>

int PosixSignalNumber(int native);
int PosixSignalReturn(void);
int PosixSignalPending(void);
int PosixSignalInit(void);
void PosixSignalPollWake(int fd);
int PosixSignalInterruptible(void);
int PosixSignalIoInterruptNumber(void);
int PosixSignalStageExitNumber(void);
void PosixSignalDeliver(void);
void PosixSignalDeliverAfterPause(int32_t mask);
void PosixSignalFork(void);
void PosixSignalExec(void);
void PosixSignalHostExec(const char *path, char *const argv[], char *const envp[], int replacing);
void PosixSignalStageExit(pid_t parent);
void PosixSignalChildComplete(void);
void PosixSignalCleanup(void);
