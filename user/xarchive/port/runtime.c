// Small C ABI adapters used only by XArchive. Codecs use 32-bit wchar_t internally.
// All paths crossing into XAPI are UTF-8 and all data I/O uses descriptors.
#include <stdint.h>
#include <unistd.h>
#include <time.h>
#include <string.h>
#include <stdlib.h>
#include <wchar.h>
#include <inttypes.h>
#include <langinfo.h>

extern int xapi_secure_random(void *, uint32_t);

int archive_random(void *p, size_t n)
{
    return n <= UINT32_MAX && !xapi_secure_random(p, n) ? 0 : -30;
}

void bz_internal_error(int code)
{
    (void)code;
    abort();
}

void explicit_bzero(void *buf, size_t length)
{
    volatile unsigned char *ptr = buf;
    while (length--) *ptr++ = 0;
}

intmax_t strtoimax(const char *s, char **end, int base)
{
    return strtol(s, end, base);
}

lldiv_t lldiv(long long n, long long d)
{
    return (lldiv_t){n / d, n % d};
}

char *nl_langinfo(nl_item item)
{
    return item == CODESET ? "UTF-8" : "";
}

size_t __ctype_get_mb_cur_max(void)
{
    return 4;
}

size_t wcslen(const wchar_t *s)
{
    const wchar_t *end = s;
    while (*end) ++end;
    return end - s;
}

wchar_t *wcschr(const wchar_t *s, wchar_t c)
{
    while (*s && *s != c) ++s;
    return *s == c ? (wchar_t *)s : NULL;
}

int mbtowc(wchar_t *out, const char *s, size_t len)
{
    if (!s) return 0;
    if (!len) return -1;
    unsigned a = (unsigned char)s[0];
    unsigned n = a < 128 ? 1 : a < 194 ? 0 : a < 224 ? 2 : a < 240 ? 3 : a <= 244 ? 4 : 0;
    if (!n || n > len) return -1;
    unsigned value = n == 1 ? a : a & (127 >> n);
    for (unsigned i = 1; i < n; ++i)
    {
        if ((s[i] & 192) != 128) return -1;
        value = (value << 6) | (s[i] & 63);
    }
    if ((n == 3 && value < 2048) || (n == 4 && value < 65536) ||
        (value >= 0xd800 && value < 0xe000) || value > 0x10ffff) return -1;
    if (out) *out = value;
    return a ? (int)n : 0;
}

int wctomb(char *s, wchar_t c)
{
    if (!s) return 0;
    if (c < 0 || c > 0x10ffff || (c >= 0xd800 && c < 0xe000)) return -1;
    int n = c < 128 ? 1 : c < 2048 ? 2 : c < 65536 ? 3 : 4;
    for (int i = n - 1; i > 0; --i)
    {
        s[i] = 128 | (c & 63);
        c >>= 6;
    }
    s[0] = (n == 1 ? 0 : n == 2 ? 192 : n == 3 ? 224 : 240) | c;
    return n;
}

// Archive timestamps are interpreted as UTC. The native ABI supplies clock_gettime.
long timezone;

time_t time(time_t *out)
{
    struct timespec ts = {0};
    clock_gettime(CLOCK_REALTIME, &ts);
    if (out) *out = ts.tv_sec;
    return ts.tv_sec;
}

static int month_days(int year, int m)
{
    static const int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return days[m] + (m == 1 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
}

time_t mktime(struct tm *tm)
{
    if (tm->tm_year < -299 || tm->tm_year > 8099 || tm->tm_mon < 0 || tm->tm_mon > 11) return -1;
    int year = tm->tm_year + 1900;
    int prior = year - 1;
    int days = (year - 1970) * 365 + prior / 4 - prior / 100 + prior / 400 - 477;
    for (int i = 0; i < tm->tm_mon; ++i) days += month_days(year, i);
    return ((days + (time_t)tm->tm_mday - 1) * 24 + tm->tm_hour) * 3600 + (time_t)tm->tm_min * 60 + tm->tm_sec;
}

struct tm *gmtime_r(const time_t *t, struct tm *tm)
{
    if (*t < -11644473600LL || *t > 253402300799LL) return NULL;
    memset(tm, 0, sizeof(*tm));
    int days = *t / 86400, sec = *t % 86400;
    if (sec < 0) { sec += 86400; --days; }
    tm->tm_hour = sec / 3600;
    tm->tm_min = sec / 60 % 60;
    tm->tm_sec = sec % 60;
    tm->tm_wday = ((days + 4) % 7 + 7) % 7;
    int year = 1970;
    while (days < 0) days += 337 + month_days(--year, 1);
    while (days >= 337 + month_days(year, 1)) days -= 337 + month_days(year++, 1);
    tm->tm_yday = days;
    tm->tm_year = year - 1900;
    while (days >= month_days(year, tm->tm_mon)) days -= month_days(year, tm->tm_mon++);
    tm->tm_mday = days + 1;
    return tm;
}

struct tm *localtime_r(const time_t *t, struct tm *tm)
{
    return gmtime_r(t, tm);
}

#include <stdio.h>

char *ctime(const time_t *value)
{
    static char text[32];
    static const char *days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    struct tm tm;
    if (!gmtime_r(value, &tm)) return NULL;
    snprintf(text, sizeof(text), "%s %s %2d %02d:%02d:%02d %d\n", days[tm.tm_wday], months[tm.tm_mon],
             tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, tm.tm_year + 1900);
    return text;
}

uintmax_t strtoumax(const char *s, char **end, int base)
{
    return strtoul(s, end, base);
}
