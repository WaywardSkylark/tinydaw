/* SPDX-License-Identifier: MIT */
/* The small OS layer under the protected-plugin host: shared memory, a control channel, a wake
 * event and a child process.  POSIX and Windows have one implementation each; the PhShm protocol,
 * plugin code and policy stay above it. */
#ifndef TINYDAW_PROT_PLATFORM_H
#define TINYDAW_PROT_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
struct pp_proc;
typedef struct pp_proc *pp_process;  /* the process and the job object that owns it */
typedef intptr_t pp_fd;              /* a named-pipe/event HANDLE, or -1 */
typedef intptr_t pp_thread;          /* a thread HANDLE */
#else
#include <pthread.h>
#include <sys/types.h>
typedef pid_t pp_process;            /* 0 when there is no child */
typedef int pp_fd;
typedef pthread_t pp_thread;
#endif

/* A thread entry point: the worker reports through the Prot's atomics, not a return value. */
typedef void (*pp_thread_fn)(void *arg);
int pp_thread_create(pp_thread *t, pp_thread_fn fn, void *arg);
int pp_thread_join(pp_thread t);

/* Monotonic milliseconds, sleep, this process's id, and the running executable's path. */
double pp_now_ms(void);
void pp_sleep_us(int us);
int pp_getpid(void);
int pp_executable_path(char *buf, size_t cap);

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

/* Control I/O.  The control channel is non-blocking: a read with nothing to read returns -1 and
 * sets errno to EAGAIN; 0 means the parent/child closed it.  wait reports readiness without
 * consuming anything, so a partial message never costs framing. */
long pp_ctrl_read(pp_fd fd, void *buf, size_t n);
long pp_ctrl_write(pp_fd fd, const void *buf, size_t n);
int pp_ctrl_send_all(pp_fd fd, const void *buf, size_t n, int timeout_ms);   /* 0 sent, -1 error */
int pp_ctrl_wait(pp_fd fd, int milliseconds);   /* 1 readable, 0 timed out, -1 closed/error */

/* The one-way wake event: the parent signals, the child waits.  An auto-reset event, so one
 * signal is one wake; wait returns 1 when it woke, 0 on timeout and -1 on error. */
int pp_wake_signal(pp_fd fd);
int pp_wake_wait(pp_fd fd, int milliseconds);

/* The child's OS process id (for diagnostics, not for killing) and the release of its handles.
 * close_process also drops the job (which kills any still-running child). */
int pp_process_id(pp_process pid);
int pp_status_crashed(int status);   /* nonzero when the wait status is a crash, not a clean exit */
void pp_close_process(pp_process pid);

#endif
