#pragma once
#include "common.h"
#include <sys/types.h>
#include <poll.h>

/* The family lock protects shared guest memory and allocator and process
 * records. Blocking host operations drop it. */
void PosixPause(void);
void PosixResume(void);
int PosixRunRoot(emuptr32_t basepage);
void PosixTerminate(uint16_t status);
int32_t PosixGo(emuptr32_t basepage, int release, int asynchronous);
int PosixWaitStage(int16_t pid, emuptr32_t usage, int32_t *result);
pid_t PosixStageHostPid(int16_t pid);
pid_t PosixChildHostPid(int16_t pid);
int PosixStagedActive(void);
int PosixImageBusy(uint32_t address);
int32_t PosixForkGuest(int16_t id, int16_t parent);
int PosixFamilyPidUsed(int16_t pid);
void PosixFamilyReservePid(int16_t pid, int reserved);
void PosixResetPidMap(void);
int16_t PosixTaskPid(void);
int16_t PosixTaskParentPid(void);
int16_t PosixRuntimeRootPid(void);
int32_t PosixLoadImage(const char *path, emuptr32_t tail, emuptr32_t env);
int32_t PosixCreateBasepage(emuptr32_t tail, emuptr32_t env);

/* Shared PID namespace for native children and staged children. */
int16_t PosixRegisterPid(int host_pid);
void PosixForgetPid(int host_pid);
ssize_t PosixRead(int fd, void *buffer, size_t count);
ssize_t PosixWrite(int fd, const void *buffer, size_t count);
int PosixPoll(struct pollfd *fds, nfds_t count, int64_t timeout);
bool PosixSearchFd(int fd);
int PosixInitSearchCookies(void);
void PosixCloseInheritedSearches(void);
int PosixHostFd(int fd);
int PosixClose(int fd);
int PosixForce(int target, int source);
int PosixAdoptFd(int fd);
void PosixTerminalLock(void);
void PosixTerminalUnlock(void);
/* Begin returns 1 for a terminal session, 0 for redirected input, or -1.
 * Only a successful terminal session must be paired with End. */
int PosixTerminalBegin(int fd);
int PosixTerminalEnd(void);
uint64_t PosixTaskOwner(void);
void PosixRootIdentity(int16_t id, int16_t parent);
int16_t PosixReservePid(int synchronous);
void PosixReleasePid(int16_t id);
void PosixBindPid(int16_t id, int native_pid, int synchronous);
int32_t PosixEnvironmentSize(uint32_t env);
int PosixOrphanChildren(uint64_t owner);
int PosixReapOrphans(void);
int PosixObserveStageExits(void);
int PosixObserveNativeExits(void);
int PosixHostExited(pid_t pid);
int PosixHasNativeChildren(void);
void PosixObserveWaitedChild(pid_t native_pid);
