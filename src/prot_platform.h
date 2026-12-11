/* SPDX-License-Identifier: MIT */
/* The small OS layer under the protected-plugin host: shared memory, a control channel, a wake
 * event and a child process.  POSIX and Windows have one implementation each; the PhShm protocol,
 * plugin code and policy stay above it. */
#ifndef TINYDAW_PROT_PLATFORM_H
#define TINYDAW_PROT_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
typedef void *pp_process;
typedef int pp_fd;                 /* a control fd, or -1: Windows named-pipe end in step 2 */
#else
#include <sys/types.h>
typedef pid_t pp_process;
typedef int pp_fd;
#endif

/* Shared memory for PhShm.  create makes a fresh object and returns a handle suitable for spawn;
 * attach maps a handle the child inherited.  close unmaps (and drops the parent's handle). */
int pp_shm_create(size_t bytes, void **map, intptr_t *handle);
int pp_shm_attach(intptr_t handle, size_t bytes, void **map);
void pp_shm_unmap(void *map, size_t bytes);
void pp_shm_drop(intptr_t handle);

/* A connected control pair and a one-way wake event.  The child end is passed to spawn; the parent
 * keeps parent_end.  Both are close-on-exec on POSIX and non-blocking. */
int pp_ctrl_pair(pp_fd *parent_end, intptr_t *child_end);
int pp_wake_pair(pp_fd *parent_end, intptr_t *child_end);

/* Start `exe --plugin-host ...` with the three child handles as fds 4, 3 and 5 (POSIX) or the
 * equivalent inherited handles (Windows).  argv is NUL-terminated; returns 0 and sets *pid. */
int pp_spawn(const char *exe, char *const argv[], intptr_t shm_child, intptr_t ctrl_child,
             intptr_t wake_child, pp_process *pid);
int pp_set_nonblock(pp_fd fd);
int pp_wait(pp_process pid, int milliseconds, int *status);   /* 0 ms polls, anything else blocks; 1 exited, 0 still running, -1 error */
int pp_kill(pp_process pid);                                  /* SIGKILL/TerminateProcess */
void pp_close_fd(pp_fd fd);

#endif
