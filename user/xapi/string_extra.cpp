#include "./include/xposix.h"

void *memmove(void *dest, const void *src, size_t n)
{
    uint8_t       *d = (uint8_t *)dest;
    const uint8_t *s = (const uint8_t *)src;
    if (d == s || n == 0) return dest;
    if (d < s)
    {
        for (size_t i = 0; i < n; ++i)
            d[i] = s[i];
    }
    else
    {
        for (size_t i = n; i > 0; --i)
            d[i - 1] = s[i - 1];
    }
    return dest;
}

void *memchr(const void *src, int ch, size_t len)
{
    const unsigned char *bytes = (const unsigned char *)src;
    for (size_t i = 0; i < len; ++i)
        if (bytes[i] == (unsigned char)ch) return (void *)(bytes + i);
    return NULL;
}

static int contains_char(const char *set, int ch)
{
    while (*set != '\0')
    {
        if ((unsigned char)*set == (unsigned char)ch) return 1;
        ++set;
    }
    return 0;
}

size_t strspn(const char *str, const char *accept)
{
    size_t n = 0;
    while (str[n] != '\0' && contains_char(accept, str[n]))
        ++n;
    return n;
}

size_t strcspn(const char *str, const char *reject)
{
    size_t n = 0;
    while (str[n] != '\0' && !contains_char(reject, str[n]))
        ++n;
    return n;
}

char *strpbrk(const char *str, const char *accept)
{
    while (*str != '\0')
    {
        if (contains_char(accept, *str)) return (char *)str;
        ++str;
    }
    return NULL;
}

int strcoll(const char *lhs, const char *rhs)
{
    return strcmp(lhs, rhs);
}

size_t strxfrm(char *dest, const char *src, size_t count)
{
    size_t len = strlen(src);
    if (count > 0)
    {
        size_t copy_len = len < count - 1 ? len : count - 1;
        memcpy(dest, src, copy_len);
        dest[copy_len] = '\0';
    }
    return len;
}

char *strerror(int errnum)
{
    static char buffer[32];
    snprintf(buffer, sizeof(buffer), "errno %d", errnum);
    return buffer;
}
