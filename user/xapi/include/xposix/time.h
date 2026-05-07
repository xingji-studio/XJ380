#pragma once

#include "../stdint.h"

#define CLOCKS_PER_SEC 1000000

typedef int64_t time_t;
typedef int64_t clock_t;

struct tm
{
    int tm_sec;
    int tm_min;
    int tm_hour;
    int tm_mday;
    int tm_mon;
    int tm_year;
    int tm_wday;
    int tm_yday;
    int tm_isdst;
};

#ifdef __cplusplus
extern "C" {
#endif

time_t time(time_t *timer);
clock_t clock(void);
double difftime(time_t time1, time_t time0);
struct tm *gmtime(const time_t *timer);
struct tm *localtime(const time_t *timer);
time_t mktime(struct tm *timeptr);
unsigned int strftime(char *str, unsigned int count, const char *format, const struct tm *timeptr);

#ifdef __cplusplus
}
#endif
