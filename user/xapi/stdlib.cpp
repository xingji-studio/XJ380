#include "./include/xposix.h"
#include "./include/libsys.h"

int *__errno_location(void)
{
    static int g_errno = 0;
    return &g_errno;
}

void exit(int status)
{
    enter_syscall(SYS_EXIT_GROUP, status, 0, 0, 0, 0, 0);
}

void abort(void)
{
    exit(1);
    for (;;) {}
}

static inline uint64_t xapi_rdtsc()
{
    uint32_t lo = 0;
    uint32_t hi = 0;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

int rand(void)
{
    return (int)(xapi_rdtsc() & 0x7fffffff);
}

char *getenv(const char *)
{
    return NULL;
}

int system(const char *command)
{
    return command == NULL ? 0 : -1;
}

static int parse_digit(int ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    return -1;
}

double strtod(const char *str, char **endptr)
{
    if (str == NULL)
    {
        if (endptr != NULL) *endptr = NULL;
        return 0.0;
    }

    const char *p = str;
    while (isspace((unsigned char)*p))
        ++p;

    int sign = 1;
    if (*p == '-')
    {
        sign = -1;
        ++p;
    }
    else if (*p == '+') { ++p; }

    const char *start = p;
    double      value = 0.0;
    while (parse_digit(*p) >= 0)
    {
        value = value * 10.0 + (double)parse_digit(*p);
        ++p;
    }

    if (*p == '.')
    {
        ++p;
        double scale = 0.1;
        while (parse_digit(*p) >= 0)
        {
            value += (double)parse_digit(*p) * scale;
            scale *= 0.1;
            ++p;
        }
    }

    if (p == start)
    {
        if (endptr != NULL) *endptr = (char *)str;
        return 0.0;
    }

    if (*p == 'e' || *p == 'E')
    {
        const char *exp_start = ++p;
        int         exp_sign  = 1;
        if (*p == '-')
        {
            exp_sign = -1;
            ++p;
        }
        else if (*p == '+') { ++p; }

        int exponent = 0;
        while (parse_digit(*p) >= 0)
        {
            exponent = exponent * 10 + parse_digit(*p);
            ++p;
        }

        if (p == exp_start || (p == exp_start + 1 && (exp_start[0] == '-' || exp_start[0] == '+'))) { p = exp_start - 1; }
        else
        {
            double factor = 1.0;
            for (int i = 0; i < exponent; ++i)
                factor *= 10.0;
            if (exp_sign < 0) value /= factor;
            else value *= factor;
        }
    }

    if (endptr != NULL) *endptr = (char *)p;
    return value * (double)sign;
}
