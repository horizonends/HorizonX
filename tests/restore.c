// SPDX-License-Identifier: MIT
// Linux test driver. Exercise the production receiver against a fragmenting
// input stream. Inject errors at real filesystem calls, including restarts.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "dash_restore.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool fault(const char *name, int call)
{
    char option[48];
    snprintf(option, sizeof(option), "%s-%d", name, call);
    const char *request = getenv("RESTORE_FAULT");
    if (!request || strcmp(request, option)) return false;
    errno = EIO;
    return true;
}

ssize_t __wrap_recv(int fd, void *buf, size_t len, int flags)
{
    (void)flags;
    return read(fd, buf, len > 113 ? 113 : len);
}

int __real_poll(struct pollfd *, nfds_t, int);
int __wrap_poll(struct pollfd *fds, nfds_t count, int timeout)
{
    static int calls;
    if (fault("stop-wait", ++calls)) dash_restore_stop();
    if (fault("timeout", 1)) return 0;
    return __real_poll(fds, count, timeout);
}

ssize_t __real_write(int, const void *, size_t);
ssize_t __wrap_write(int fd, const void *buf, size_t len)
{
    static int calls;
    if (fault("write", ++calls)) return -1;
    if (fault("short", calls)) len /= 2;
    ssize_t n = __real_write(fd, buf, len);
    if (fault("stop-write", calls)) _exit(77);
    return n;
}

int __real_fsync(int);
int __wrap_fsync(int fd)
{
    static int calls;
    return fault("flush", ++calls) ? -1 : __real_fsync(fd);
}

int __real_close(int);
int __wrap_close(int fd)
{
    static int calls;
    int rc = __real_close(fd);
    return fault("close", ++calls) ? -1 : rc;
}

int __real_renameat2(int, const char *, int, const char *, unsigned);
int __wrap_renameat2(int a, const char *from, int b, const char *to, unsigned flags)
{
    static int calls;
    if (fault("move", ++calls)) return -1;
    int rc = __real_renameat2(a, from, b, to, flags);
    if (!rc && fault("stop-move", calls)) _exit(77);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "recover"))
        return dash_restore_recover() ? 0 : RESTORE_RECOVERY_NEEDED;
    if (argc != 2) return 3;
    char path[RESTORE_PATH_SIZE];
    restore_result_t result = dash_restore_receive(STDIN_FILENO, argv[1], path);
    if (path[0]) puts(path);
    return result;
}
