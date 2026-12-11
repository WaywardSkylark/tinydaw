/* SPDX-License-Identifier: MIT */
#include "prot_platform.h"

#ifdef _WIN32

int pp_shm_create(size_t bytes, void **map, intptr_t *handle) { (void)bytes; (void)map; (void)handle; return -1; }
int pp_shm_attach(intptr_t handle, size_t bytes, void **map) { (void)handle; (void)bytes; (void)map; return -1; }
void pp_shm_unmap(void *map, size_t bytes) { (void)map; (void)bytes; }
void pp_shm_drop(intptr_t handle) { (void)handle; }
int pp_ctrl_pair(pp_fd *parent_end, intptr_t *child_end) { (void)parent_end; (void)child_end; return -1; }
int pp_wake_pair(pp_fd *parent_end, intptr_t *child_end) { (void)parent_end; (void)child_end; return -1; }
int pp_spawn(const char *exe, char *const argv[], intptr_t shm_child, intptr_t ctrl_child,
             intptr_t wake_child, pp_process *pid) {
    (void)exe; (void)argv; (void)shm_child; (void)ctrl_child; (void)wake_child; (void)pid; return -1;
}
int pp_set_nonblock(pp_fd fd) { (void)fd; return -1; }
int pp_wait(pp_process pid, int milliseconds, int *status) { (void)pid; (void)milliseconds; if (status) *status = 0; return -1; }
int pp_kill(pp_process pid) { (void)pid; return -1; }
void pp_close_fd(pp_fd fd) { (void)fd; }

#else

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/eventfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

int pp_shm_create(size_t bytes, void **map, intptr_t *handle)
{
    int fd = memfd_create("tinydaw-plugin-ph", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)bytes) != 0) {
        if (fd >= 0) close(fd);
        return -1;
    }
    void *m = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) { close(fd); return -1; }
    *map = m;
    *handle = fd;
    return 0;
}

int pp_shm_attach(intptr_t handle, size_t bytes, void **map)
{
    void *m = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, (int)handle, 0);
    if (m == MAP_FAILED) return -1;
    *map = m;
    return 0;
}

void pp_shm_unmap(void *map, size_t bytes) { if (map) munmap(map, bytes); }
void pp_shm_drop(intptr_t handle) { if (handle >= 0) close((int)handle); }

int pp_ctrl_pair(pp_fd *parent_end, intptr_t *child_end)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) return -1;
    *parent_end = sv[0];
    *child_end = sv[1];
    return 0;
}

int pp_wake_pair(pp_fd *parent_end, intptr_t *child_end)
{
    int e = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (e < 0) return -1;
    *parent_end = e;
    int w = fcntl(e, F_DUPFD_CLOEXEC, 100);
    if (w < 0) { close(e); return -1; }
    *child_end = w;
    return 0;
}

int pp_spawn(const char *exe, char *const argv[], intptr_t shm_child, intptr_t ctrl_child,
             intptr_t wake_child, pp_process *pid)
{
    int shm_src = fcntl((int)shm_child, F_DUPFD_CLOEXEC, 100);
    int ctrl_src = fcntl((int)ctrl_child, F_DUPFD_CLOEXEC, 101);
    int wake_src = fcntl((int)wake_child, F_DUPFD_CLOEXEC, 102);
    if (shm_src < 0 || ctrl_src < 0 || wake_src < 0) {
        if (shm_src >= 0) close(shm_src);
        if (ctrl_src >= 0) close(ctrl_src);
        if (wake_src >= 0) close(wake_src);
        return -1;
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, shm_src, 4);
    posix_spawn_file_actions_adddup2(&fa, ctrl_src, 3);
    posix_spawn_file_actions_adddup2(&fa, wake_src, 5);
    pid_t child = -1;
    int rc = posix_spawn(&child, exe, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(shm_src); close(ctrl_src); close(wake_src);
    if (rc != 0) return -1;
    *pid = child;
    return 0;
}

int pp_set_nonblock(pp_fd fd)
{
    int fl = fcntl(fd, F_GETFL, 0);
    return fl < 0 ? -1 : fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

int pp_wait(pp_process pid, int milliseconds, int *status)
{
    int st = 0;
    pid_t w = waitpid(pid, &st, milliseconds ? 0 : WNOHANG);
    if (w == 0) return 0;
    if (w != pid) return -1;
    if (status) *status = st;
    return 1;
}

int pp_kill(pp_process pid) { return kill(pid, SIGKILL); }
void pp_close_fd(pp_fd fd) { if (fd >= 0) close(fd); }

#endif
