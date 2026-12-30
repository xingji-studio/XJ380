#pragma once
#include <string.h>

static inline bool xarchive_document(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (!dot) return false;
    const char *suffixes[] = {".zip", ".tar", ".7z", ".rar", ".iso", ".gz", ".tgz", ".bz2", ".tbz2",
                              ".tbz", ".xz", ".txz", ".zst", ".tzst"};
    const char *end = path + strlen(path);
    const char *digits = dot + 1;
    if (*digits == 'r' || *digits == 'R' || *digits == 'z' || *digits == 'Z')
    {
        ++digits;
        if (end - digits >= 2 && end - digits <= 5 && strspn(digits, "0123456789") == (size_t)(end - digits))
            return true;
    }
    else if (end - digits >= 3 && end - digits <= 6 && strspn(digits, "0123456789") == (size_t)(end - digits))
        end = dot;
    for (const char *suffix : suffixes)
    {
        size_t len = strlen(suffix);
        if (len < (size_t)(end - path) && !strncasecmp(end - len, suffix, len)) return true;
    }
    return false;
}
