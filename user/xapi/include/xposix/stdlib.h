#pragma once

#include "../krlibc.h"

#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1

#ifdef __cplusplus
extern "C" {
#endif

void exit(int status);
void abort(void) __attribute__((noreturn));
int rand(void);
char *getenv(const char *name);
double strtod(const char *str, char **endptr);
int system(const char *command);

#ifdef __cplusplus
}
#endif
