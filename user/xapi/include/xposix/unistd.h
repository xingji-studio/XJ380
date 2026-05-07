#pragma once

#include "../stdint.h"

#include "../krlibc.h"

#ifdef __cplusplus
extern "C" {
#endif

uint64_t fork();
uint64_t vfork();

int wait(int *status);
int waitpid(int pid, int *status, int options);
int close(int fd);
uint64_t execve(char *filename, char *argv[], char *envp[]);
int      chdir(char *path);
char    *getcwd(char *buffer, uint64_t length);
int      remove(const char *path);
int      rename(const char *old_path, const char *new_path);

#ifdef __cplusplus
}
#endif
