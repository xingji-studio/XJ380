#pragma once

#include "../stdint.h"

#include "../krlibc.h"

uint64_t fork();
uint64_t vfork();

uint64_t execve(char *filename, char *argv[], char *envp[]);
int      close(int fd);
int      pipe(int pipefd[2]);
struct pollfd {
    int   fd;
    short events;
    short revents;
};
#define POLLIN  0x0001
#define POLLPRI 0x0002
#define POLLOUT 0x0004
#define POLLERR 0x0008
#define POLLHUP 0x0010
#define POLLNVAL 0x0020
struct timespec {
    long tv_sec;
    long tv_nsec;
};
struct timeval {
    long tv_sec;
    long tv_usec;
};
#define FD_SETSIZE 1024
typedef unsigned long sigset_t;
typedef struct {
    unsigned long fds_bits[FD_SETSIZE / 8 / sizeof(long)];
} fd_set;
static inline void FD_ZERO(fd_set *set)
{
    memset(set, 0, sizeof(fd_set));
}
static inline void FD_SET(int fd, fd_set *set)
{
    set->fds_bits[(unsigned int)fd / (8U * sizeof(unsigned long))] |=
        1UL << ((unsigned int)fd % (8U * sizeof(unsigned long)));
}
static inline void FD_CLR(int fd, fd_set *set)
{
    set->fds_bits[(unsigned int)fd / (8U * sizeof(unsigned long))] &=
        ~(1UL << ((unsigned int)fd % (8U * sizeof(unsigned long))));
}
static inline int FD_ISSET(int fd, const fd_set *set)
{
    return (set->fds_bits[(unsigned int)fd / (8U * sizeof(unsigned long))] &
            (1UL << ((unsigned int)fd % (8U * sizeof(unsigned long))))) != 0;
}
int      poll(struct pollfd *fds, uint64_t nfds, int timeout);
int      select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, struct timeval *timeout);
int      pselect6(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, struct timespec *timeout,
                  const sigset_t *sigmask);
int      chdir(char *path);
char    *getcwd(char *buffer, uint64_t length);
