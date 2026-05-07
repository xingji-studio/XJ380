#include "./include/xposix.h"
#include "./include/libsys.h"

static inline uint64_t time_rdtsc()
{
    uint32_t lo = 0;
    uint32_t hi = 0;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

time_t time(time_t *timer)
{
    time_t now = (time_t)(time_rdtsc() / 1000000ULL);
    if (timer != NULL) *timer = now;
    return now;
}

clock_t clock(void)
{
    return (clock_t)(time_rdtsc() / 1000ULL);
}

double difftime(time_t time1, time_t time0)
{
    return (double)(time1 - time0);
}

static struct tm *fill_simple_tm(const time_t *timer, struct tm *out)
{
    if (out == NULL) return NULL;
    memset(out, 0, sizeof(*out));
    if (timer != NULL)
    {
        time_t seconds = *timer;
        out->tm_sec    = (int)(seconds % 60);
        out->tm_min    = (int)((seconds / 60) % 60);
        out->tm_hour   = (int)((seconds / 3600) % 24);
        out->tm_mday   = 1;
    }
    return out;
}

struct tm *gmtime(const time_t *timer)
{
    static struct tm tm_value;
    return fill_simple_tm(timer, &tm_value);
}

struct tm *localtime(const time_t *timer)
{
    return gmtime(timer);
}

time_t mktime(struct tm *timeptr)
{
    if (timeptr == NULL) return (time_t)-1;
    return (time_t)timeptr->tm_sec + (time_t)timeptr->tm_min * 60 + (time_t)timeptr->tm_hour * 3600;
}

unsigned int strftime(char *str, unsigned int count, const char *, const struct tm *)
{
    if (str != NULL && count > 0) str[0] = '\0';
    return 0;
}
