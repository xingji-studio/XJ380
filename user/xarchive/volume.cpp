#include "volume.h"
#include "internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include <xi18n.h>

struct Extension
{
    const char *suffix;
    int format;
};

static const Extension extensions[] = {
    {".tar.gz", XA_FORMAT_TGZ}, {".tar.bz2", XA_FORMAT_TBZ}, {".tar.xz", XA_FORMAT_TXZ},
    {".tar.zst", XA_FORMAT_TZST}, {".tgz", XA_FORMAT_TGZ}, {".tbz2", XA_FORMAT_TBZ},
    {".tbz", XA_FORMAT_TBZ}, {".txz", XA_FORMAT_TXZ}, {".tzst", XA_FORMAT_TZST},
    {".gz", XA_FORMAT_GZ}, {".bz2", XA_FORMAT_BZ2}, {".xz", XA_FORMAT_XZ}, {".zst", XA_FORMAT_ZST},
    {".zip", XA_FORMAT_ZIP}, {".tar", XA_FORMAT_TAR}, {".7z", XA_FORMAT_7Z},
    {".rar", XA_FORMAT_RAR}, {".iso", XA_FORMAT_ISO}
};

static bool digits(const char *s)
{
    if (!*s) return false;
    while (*s)
    {
        if (*s < '0' || *s > '9') return false;
        ++s;
    }
    return true;
}

static int match_extension(const char *path, size_t *stem)
{
    const char *dot = strrchr(path, '.');
    size_t length = strlen(path);
    if (dot && strlen(dot) >= 4 && digits(dot + 1)) length = dot - path;
    if (dot && strlen(dot) >= 4 && digits(dot + 2))
    {
        if (dot[1] == 'r' || dot[1] == 'R' || dot[1] == 'z' || dot[1] == 'Z')
        {
            if (stem) *stem = dot - path;
            return dot[1] == 'r' || dot[1] == 'R' ? XA_FORMAT_RAR : XA_FORMAT_ZIP;
        }
    }
    for (const Extension &ext : extensions)
    {
        size_t n = strlen(ext.suffix);
        if (length >= n && !strncasecmp(path + length - n, ext.suffix, n))
        {
            size_t end = length - n;
            if (ext.format == XA_FORMAT_RAR)
            {
                size_t i = end;
                while (i && path[i - 1] >= '0' && path[i - 1] <= '9') --i;
                if (i != end && i >= 5 && !strncasecmp(path + i - 5, ".part", 5)) end = i - 5;
            }
            if (stem) *stem = end;
            return ext.format;
        }
    }
    return XA_FORMAT_UNKNOWN;
}

int xa_path_format(const char *path)
{
    return path ? match_extension(path, NULL) : XA_FORMAT_UNKNOWN;
}

size_t xa_stem_length(const char *path)
{
    size_t end = strlen(path);
    match_extension(path, &end);
    return end;
}

bool xa_parse_volume(const char *s, uint64_t *bytes)
{
    uint64_t n = 0;
    while (*s >= '0' && *s <= '9')
    {
        if (n > (0x7fffffffffffffffULL - (unsigned)(*s - '0')) / 10) return false;
        n = n * 10 + *s++ - '0';
    }
    unsigned shift = 0;
    if (*s)
    {
        switch (*s++)
        {
        case 'k': case 'K': shift = 10; break;
        case 'm': case 'M': shift = 20; break;
        case 'g': case 'G': shift = 30; break;
        default: return false;
        }
        if (*s && strcasecmp(s, "B") && strcasecmp(s, "iB")) return false;
    }
    if (!n || n > (0x7fffffffffffffffULL >> shift)) return false;
    *bytes = n << shift;
    return true;
}

void xa_clear_password(char *p, size_t n)
{
    volatile char *v = p;
    while (n--) *v++ = 0;
}

static bool exists(const char *path)
{
    struct stat info;
    return !lstat(path, &info);
}

bool xa_is_split(const char *path)
{
    size_t stem = xa_stem_length(path);
    int format = xa_path_format(path);
    const char *suffix = path + stem;
    const char *dot = strrchr(suffix, '.');
    if (dot && digits(dot + 1)) return true;
    if (format != XA_FORMAT_ZIP) return false;
    if (strcasecmp(suffix, ".zip")) return true;
    char first[XA_PATH_MAX];
    if (stem + 5 > sizeof(first)) return false;
    memcpy(first, path, stem);
    memcpy(first + stem, ".z01", 5);
    return exists(first);
}

bool XaVolumes::name(unsigned part, char *out) const
{
    size_t n = strlen(base);
    if (n + 18 >= XA_PATH_MAX && kind != SINGLE) return false;
    memcpy(out, base, n + 1);
    if (kind == SINGLE) return part == 0;
    if (kind == ZIP_DISK && part + 1 == count)
    {
        memcpy(out + n, ".zip", 5);
        return true;
    }
    if (kind == RAR_OLD && !part)
    {
        memcpy(out + n, ".rar", 5);
        return true;
    }
    const char *prefix = kind == RAR_PART ? ".part" : kind == RAR_OLD ? ".r" : kind == ZIP_DISK ? ".z" : ".";
    size_t len = strlen(prefix);
    memcpy(out + n, prefix, len);
    n += len;
    unsigned value = kind == RAR_OLD ? part - 1 : part + 1;
    char reversed[12];
    size_t used = 0;
    do
    {
        reversed[used++] = '0' + value % 10;
        value /= 10;
    } while (value || used < width);
    while (used) out[n++] = reversed[--used];
    if (kind == RAR_PART) memcpy(out + n, ".rar", 5);
    else out[n] = 0;
    return true;
}

bool XaVolumes::open_input(const char *path, char *error, size_t capacity)
{
    fd = -1;
    if (!absolute_path(base, sizeof(base), path)) return false;
    size_t stem = xa_stem_length(base);
    char *suffix = base + stem;
    char *dot = strrchr(base, '.');
    int format = xa_path_format(base);
    unsigned requested = 0;
    char part[XA_PATH_MAX];
    if (dot && digits(dot + 1) && strlen(dot) >= 4)
    {
        kind = NUMBERED;
        if (strlen(dot) > 7) return false;
        requested = atoi(dot + 1);
        width = strlen(dot + 1);
        *dot = 0;
    }
    else if (format == XA_FORMAT_RAR && !strncasecmp(suffix, ".part", 5))
    {
        kind = RAR_PART;
        width = dot - suffix - 5;
        if (!width || width > 6) return false;
        requested = atoi(suffix + 5);
        *suffix = 0;
    }
    else if (format == XA_FORMAT_RAR || (format == XA_FORMAT_ZIP && xa_is_split(base)))
    {
        kind = format == XA_FORMAT_RAR ? RAR_OLD : ZIP_DISK;
        width = 2;
        if (digits(suffix + 2)) requested = atoi(suffix + 2) + (kind == RAR_OLD ? 2 : 0);
        *suffix = 0;
        if (kind == RAR_OLD && !requested && name(1, part) && !exists(part))
        {
            kind = SINGLE;
            if (!absolute_path(base, sizeof(base), path)) return false;
        }
    }
    for (unsigned i = 0; i < 65535; ++i)
    {
        if (!name(i, part)) return false;
        bool last = kind == SINGLE;
        if (!exists(part))
        {
            if (i + 1 < requested || (name(i + 1, part) && exists(part)) || !i)
            {
                name(i, part);
                snprintf(error, capacity, xapi_Translate(xa_language, "xarchive.error.volume_missing",
                                                       "缺少分卷或文件 %s"), part);
                return false;
            }
            if (kind != ZIP_DISK) return true;
            count = i + 1;
            if (!name(i, part)) return false;
            last = true;
        }
        struct stat st;
        if (lstat(part, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
            (uint64_t)st.st_size > 0x7fffffffffffffffULL - size) return false;
        if ((i & 63) == 0)
        {
            void *p = realloc(offsets, (i + 65) * sizeof(uint64_t));
            if (!p) return false;
            offsets = (uint64_t *)p;
        }
        offsets[i] = size;
        size += st.st_size;
        offsets[i + 1] = size;
        count = i + 1;
        if (last) return kind != ZIP_DISK || load_zip_directory();
    }
    return false;
}

ssize_t XaVolumes::read_data(void *bytes, size_t length)
{
    if (position == size) return 0;
    if (position > size || !count) return -1;
    if (directory && position >= directory_start)
    {
        if (length > size - position) length = size - position;
        memcpy(bytes, directory + (position - directory_start), length);
        position += length;
        return length;
    }
    if (directory && length > directory_start - position) length = directory_start - position;
    if (fd < 0 || position < offsets[active] || position >= offsets[active + 1])
    {
        if (fd >= 0) close(fd);
        fd = -1;
        unsigned lo = 0, hi = count;
        while (hi - lo > 1)
        {
            unsigned mid = (lo + hi) / 2;
            if (offsets[mid] <= position) lo = mid;
            else hi = mid;
        }
        active = lo;
        char path[XA_PATH_MAX];
        if (!name(active, path) || (fd = open(path, O_RDONLY | O_NOFOLLOW)) < 0) return -1;
    }
    if (lseek(fd, position - offsets[active], SEEK_SET) < 0) return -1;
    uint64_t left = offsets[active + 1] - position;
    if (length > left) length = left;
    ssize_t n;
    do n = read(fd, bytes, length); while (n < 0 && errno == EINTR);
    if (n <= 0) return -1;
    position += n;
    return n;
}

bool XaVolumes::open_output(const char *path, uint64_t volume_size)
{
    fd = -1;
    limit = volume_size;
    kind = limit ? NUMBERED : SINGLE;
    width = 3;
    return absolute_path(base, sizeof(base), path) && !exists(base) && next_output();
}

bool XaVolumes::owns(const char *path) const
{
    if (!strcmp(base, path)) return true;
    size_t n = strlen(base);
    return limit && !strncmp(path, base, n) && path[n] == '.' && digits(path + n + 1) &&
           strlen(path + n + 1) >= 3 && (unsigned)atoi(path + n + 1) <= count;
}

bool XaVolumes::next_output()
{
    if (fd >= 0)
    {
        int previous = fd;
        fd = -1;
        if (close(previous) != 0) return false;
    }
    char path[XA_PATH_MAX];
    if (count >= 65535 || !name(count, path) || exists(path)) return false;
    fd = open(path, O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW, 0644);
    if (fd < 0) return false;
    ++count;
    position = 0;
    return true;
}

bool XaVolumes::write_data(const void *bytes, size_t length)
{
    while (length)
    {
        if (limit && position == limit && !next_output()) return false;
        size_t amount = length;
        if (limit && amount > limit - position) amount = limit - position;
        if (!write_all(fd, bytes, amount)) return false;
        position += amount;
        bytes = (const unsigned char *)bytes + amount;
        length -= amount;
    }
    return true;
}

bool XaVolumes::close_files(bool discard)
{
    bool ok = fd < 0 || close(fd) == 0;
    fd = -1;
    if (!offsets && limit && ok && count)
    {
        char next[XA_PATH_MAX];
        if (!name(count, next) || exists(next)) ok = false;
    }
    if (discard || (!ok && !offsets))
    {
        char path[XA_PATH_MAX];
        for (unsigned i = 0; i < count; ++i)
            if (name(i, path)) unlink(path);
    }
    free(directory);
    directory = NULL;
    free(offsets);
    offsets = NULL;
    return ok;
}

bool XaVolumes::read_range(uint64_t start, void *out, size_t length)
{
    position = start;
    while (length)
    {
        ssize_t got = read_data(out, length);
        if (got <= 0) return false;
        length -= got;
        out = (uint8_t *)out + got;
    }
    return true;
}

static uint16_t zip16(const uint8_t *p)
{
    return p[0] | (p[1] << 8);
}

static uint32_t zip32(const uint8_t *p)
{
    return zip16(p) | ((uint32_t)zip16(p + 2) << 16);
}

// A split ZIP uses disk-relative offsets. Present a single-disk view of its
// central directory to libarchive without rewriting or joining the source files.
bool XaVolumes::load_zip_directory()
{
    if (size < 22 || count < 2) return false;
    size_t tail = size < 65557 ? size : 65557;
    uint8_t *end = (uint8_t *)malloc(tail);
    if (!end) return false;
    bool ok = read_range(size - tail, end, tail);
    size_t pos = tail - 22;
    while (ok && (zip32(end + pos) != 0x06054b50 || zip16(end + pos + 20) != tail - pos - 22))
    {
        if (!pos) ok = false;
        else --pos;
    }
    unsigned disk = ok ? zip16(end + pos + 6) : count;
    if (disk >= count || zip16(end + pos + 4) != count - 1)
    {
        free(end);
        return false;
    }
    directory_start = offsets[disk] + zip32(end + pos + 16);
    uint64_t eocd = size - tail + pos;
    uint32_t bytes = zip32(end + pos + 12);
    unsigned entries = zip16(end + pos + 10);
    free(end);
    if (directory_start >= offsets[disk + 1] || directory_start > 0xfffffffeULL ||
        directory_start + bytes != eocd || bytes > 64U * 1024 * 1024 || entries == 65535)
        return false;
    uint8_t *copy = (uint8_t *)malloc(size - directory_start);
    if (!copy) return false;
    if (!read_range(directory_start, copy, size - directory_start))
    {
        free(copy);
        return false;
    }
    directory = copy;
    position = 0;
    pos = 0;
    for (unsigned i = 0; i < entries; ++i)
    {
        if (pos > bytes || bytes - pos < 46 || zip32(copy + pos) != 0x02014b50) return false;
        uint8_t *record = copy + pos;
        unsigned part = zip16(record + 34);
        if (part >= count) return false;
        uint64_t local = offsets[part] + zip32(record + 42);
        if (local >= offsets[part + 1] || local >= directory_start) return false;
        memset(record + 34, 0, 2);
        memcpy(record + 42, &local, 4);
        pos += 46 + zip16(record + 28) + zip16(record + 30) + zip16(record + 32);
    }
    if (pos != bytes) return false;
    memset(copy + pos + 4, 0, 4);
    memcpy(copy + pos + 8, copy + pos + 10, 2);
    memcpy(copy + pos + 16, &directory_start, 4);
    return true;
}
