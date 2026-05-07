#pragma once

#include "../krlibc.h"

#ifdef __cplusplus
extern "C" {
#endif

void   *memmove(void *dest, const void *src, size_t n);
void   *memchr(const void *src, int ch, size_t len);
size_t  strspn(const char *str, const char *accept);
size_t  strcspn(const char *str, const char *reject);
char   *strpbrk(const char *str, const char *accept);
size_t  strxfrm(char *dest, const char *src, size_t count);
int     strcoll(const char *lhs, const char *rhs);
char   *strerror(int errnum);

#ifdef __cplusplus
}
#endif
