#include "./include/xposix.h"
#include "./include/libsys.h"

uint64_t fork()
{
    return enter_syscall(SYS_FORK, 0, 0, 0, 0, 0, 0);
}

uint64_t vfork()
{
    return enter_syscall(SYS_VFORK, 0, 0, 0, 0, 0, 0);
}

uint64_t execve(char *filename, char *argv[], char *envp[])
{
    return enter_syscall(SYS_EXECVE, (uint64_t)filename, (uint64_t)argv, (uint64_t)envp, 0, 0, 0);
}

int close(int fd)
{
    return (int)enter_syscall(SYS_CLOSE, (uint64_t)fd, 0, 0, 0, 0, 0);
}

int pipe(int pipefd[2])
{
    return (int)enter_syscall(SYS_PIPE, (uint64_t)pipefd, 0, 0, 0, 0, 0);
}

int poll(struct pollfd *fds, uint64_t nfds, int timeout)
{
    return (int)enter_syscall(SYS_POLL, (uint64_t)fds, nfds, (uint64_t)timeout, 0, 0, 0);
}

int select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, struct timeval *timeout)
{
    return (int)enter_syscall(SYS_SELECT, (uint64_t)nfds, (uint64_t)readfds, (uint64_t)writefds,
                              (uint64_t)exceptfds, (uint64_t)timeout, 0);
}

typedef struct {
    sigset_t *ss;
    uint64_t  ss_len;
} WeirdPselect6;

int pselect6(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, struct timespec *timeout,
             const sigset_t *sigmask)
{
    WeirdPselect6 arg;
    arg.ss = (sigset_t *)sigmask;
    arg.ss_len = sizeof(sigset_t);
    return (int)enter_syscall(SYS_PSELECT6, (uint64_t)nfds, (uint64_t)readfds, (uint64_t)writefds,
                              (uint64_t)exceptfds, (uint64_t)timeout, (uint64_t)&arg);
}

int chdir(char *path)
{
    return (int)enter_syscall(SYS_CHDIR, (uint64_t)path, 0, 0, 0, 0, 0);
}

char *getcwd(char *buffer, uint64_t length)
{
    if (buffer == NULL || length == 0) return NULL;
    int ret = (int)enter_syscall(SYS_GETCWD, (uint64_t)buffer, length, 0, 0, 0, 0);
    if (ret < 0) return NULL;
    return buffer;
}
