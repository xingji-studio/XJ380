#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int remove(const char *path)
{
    return unlink(path);
}

int puts(const char *str)
{
    return printf("%s\n", str);
}

int putchar(int c)
{
    return printf("%c", c);
}

int system(const char *command)
{
    (void)command;
    return -1;
}

double atan(double x)
{
    double abs_x = x < 0.0 ? -x : x;
    double result;

    if (abs_x > 1.0) { result = 1.5707963267948966 - abs_x / (abs_x * abs_x + 0.280872); }
    else { result = x / (1.0 + 0.280872 * x * x); }

    return x < 0.0 ? -result : result;
}

double atof(const char *str)
{
    int    sign     = 1;
    double result   = 0.0;
    double fraction = 0.1;

    while (*str == ' ' || *str == '\t')
        ++str;
    if (*str == '-')
    {
        sign = -1;
        ++str;
    }
    else if (*str == '+') { ++str; }

    while (*str >= '0' && *str <= '9')
    {
        result = result * 10.0 + (double)(*str - '0');
        ++str;
    }

    if (*str == '.')
    {
        ++str;
        while (*str >= '0' && *str <= '9')
        {
            result   += (double)(*str - '0') * fraction;
            fraction *= 0.1;
            ++str;
        }
    }

    return sign * result;
}

double fabs(double x)
{
    return x < 0.0 ? -x : x;
}

int sscanf(const char *str, const char *format, ...)
{
    char   *end;
    int     base = 10;
    va_list args;

    while (*format == ' ' || *format == '\t')
        ++format;
    while (*str == ' ' || *str == '\t')
        ++str;
    while (*format != '\0' && *format != '%')
        ++format;
    if (*format != '%') return 0;

    ++format;
    if (*format == 'x' || *format == 'X')
        base = 16;
    else if (*format == 'o')
        base = 8;
    else if (*format == 'i')
        base = 0;
    else if (*format != 'd')
        return 0;

    va_start(args, format);
    int    *output = va_arg(args, int *);
    int64_t value  = strtol(str, &end, base);
    va_end(args);
    if (end == str) return 0;
    *output = (int)value;
    return 1;
}
