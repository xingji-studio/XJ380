#include "./include/xposix.h"

struct lconv *localeconv(void)
{
    static struct lconv c_locale = {(char *)"."};
    return &c_locale;
}

char *setlocale(int, const char *locale)
{
    if (locale == NULL || locale[0] == '\0' || strcmp(locale, "C") == 0) return (char *)"C";
    return NULL;
}
