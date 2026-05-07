#pragma once

#define SIGINT 2
#define SIG_DFL ((void (*)(int))0)
#define SIG_IGN ((void (*)(int))1)

typedef int sig_atomic_t;

#ifdef __cplusplus
extern "C" {
#endif

void (*signal(int sig, void (*handler)(int)))(int);

#ifdef __cplusplus
}
#endif
