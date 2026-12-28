#include "../xarchive/archive.h"
#include <x3api.h>
#include <xj380_i18n.h>
#include <xpermissions.h>
#include <fcntl.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace
{
constexpr UINT64 BUTTON_OPEN = 1;
constexpr UINT64 BUTTON_APPLY = 2;
constexpr UINT64 BUTTON_CLOSE = 3;
constexpr size_t PATH_BYTES = 1024;
constexpr size_t XUP_LEGACY_HEADER_BYTES = 8;
constexpr size_t XUP_HEADER_BYTES = 24;
constexpr unsigned char MAGIC[4] = {'7', 'X', 'U', 'P'};
constexpr unsigned char SEVEN_ZIP_MAGIC[6] = {0x37, 0x7a, 0xbc, 0xaf, 0x27, 0x1c};

struct XjVersion
{
    unsigned x3_major;
    unsigned x3_minor;
    unsigned x3_mday;
    unsigned patch;
};

HDLE window_handle = 0;
int language = XJ380_LANGUAGE_ZH_CN;
bool running = true;
bool auto_apply = false;
char package_path[PATH_BYTES] = {};
char notice[256] = {};

const char *tr(const char *key, const char *fallback)
{
    return xapi_Translate(language, key, fallback);
}

void set_notice(const char *value)
{
    snprintf(notice, sizeof(notice), "%s", value ? value : "");
    xapi_RefreshWindow(window_handle);
}

bool safe_relative(const char *path)
{
    if (!path || !path[0] || path[0] == '/' || path[0] == '\\') return false;
    const char *part = path;
    for (const char *p = path;; ++p)
    {
        if (*p == '\\' || *p == ':' || ((unsigned char)*p < 32 && *p != '\0')) return false;
        if (*p == '/' || *p == '\0')
        {
            size_t length = (size_t)(p - part);
            if (!length || (length == 1 && part[0] == '.') || (length == 2 && part[0] == '.' && part[1] == '.'))
                return false;
            if (*p == '\0') break;
            part = p + 1;
        }
    }
    return strlen(path) < PATH_BYTES - 1;
}

bool update_path_allowed(const char *path)
{
    if (!safe_relative(path)) return false;
    const char *slash = strchr(path, '/');
    size_t first_size = slash ? (size_t)(slash - path) : strlen(path);
    if ((first_size == 5 && !strncmp(path, "users", first_size)) ||
        (first_size == 4 && !strncmp(path, "home", first_size)) ||
        (first_size == 3 && !strncmp(path, "var", first_size)) ||
        (first_size == 3 && !strncmp(path, "run", first_size)) ||
        (first_size == 3 && !strncmp(path, "tmp", first_size)) ||
        (first_size == 4 && !strncmp(path, "proc", first_size)) ||
        (first_size == 3 && !strncmp(path, "sys", first_size)) ||
        (first_size == 3 && !strncmp(path, "dev", first_size)) ||
        (first_size == 3 && !strncmp(path, "mnt", first_size)) ||
        (first_size == 5 && !strncmp(path, "media", first_size))) return false;
    if (first_size == 6 && !strncmp(path, "config", first_size))
        return !strncmp(path, "config/system/", 14) || !strcmp(path, "config/system");
    return strcmp(path, "EFI/XJ380/root.bin") != 0;
}

bool path_join(char *out, size_t capacity, const char *left, const char *right)
{
    int length = snprintf(out, capacity, "%s/%s", left, right);
    return length >= 0 && (size_t)length < capacity;
}

bool remove_tree(const char *path)
{
    struct stat info = {};
    if (lstat(path, &info) < 0) return errno == ENOENT;
    if (!S_ISDIR(info.st_mode)) return unlink(path) == 0;
    DIR *directory = opendir(path);
    if (!directory) return false;
    bool success = true;
    struct dirent *entry;
    while ((entry = readdir(directory)) != nullptr)
    {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        char child[PATH_BYTES];
        if (!path_join(child, sizeof(child), path, entry->d_name) || !remove_tree(child)) success = false;
    }
    closedir(directory);
    return success && (rmdir(path) == 0 || errno == ENOENT);
}

struct TemporaryDirectoryGuard
{
    char path[PATH_BYTES];

    explicit TemporaryDirectoryGuard(const char *value)
    {
        snprintf(path, sizeof(path), "%s", value);
    }

    ~TemporaryDirectoryGuard()
    {
        remove_tree(path);
    }
};

bool ensure_directory(const char *path)
{
    char current[PATH_BYTES];
    if (strlen(path) >= sizeof(current)) return false;
    strcpy(current, path);
    size_t length = strlen(current);
    for (size_t i = 1; i <= length; ++i)
    {
        if (current[i] != '/' && current[i] != '\0') continue;
        char saved = current[i];
        current[i] = '\0';
        struct stat info = {};
        if (lstat(current, &info) < 0)
        {
            if (mkdir(current, 0755) < 0 && errno != EEXIST) return false;
        }
        else if (!S_ISDIR(info.st_mode) || S_ISLNK(info.st_mode)) return false;
        current[i] = saved;
    }
    return true;
}

bool read_all_file(const char *path, char *buffer, size_t capacity, size_t *used)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) return false;
    size_t total = 0;
    while (total + 1 < capacity)
    {
        ssize_t got = read(fd, buffer + total, capacity - total - 1);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) { close(fd); return false; }
        if (!got) break;
        total += (size_t)got;
    }
    close(fd);
    buffer[total] = '\0';
    if (used) *used = total;
    return true;
}

bool read_exact(int file, void *buffer, size_t bytes)
{
    unsigned char *cursor = (unsigned char *)buffer;
    size_t total = 0;
    while (total < bytes)
    {
        ssize_t got = read(file, cursor + total, bytes - total);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return false;
        total += (size_t)got;
    }
    return true;
}

ssize_t read_available(int file, void *buffer, size_t capacity)
{
    unsigned char *cursor = (unsigned char *)buffer;
    size_t total = 0;
    while (total < capacity)
    {
        ssize_t got = read(file, cursor + total, capacity - total);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return -1;
        if (!got) break;
        total += (size_t)got;
    }
    return (ssize_t)total;
}

bool valid_release_date(unsigned value)
{
    if (value < 10000101 || value > 99991231) return false;
    unsigned year = value / 10000, month = value / 100 % 100, day = value % 100;
    if (month < 1 || month > 12 || day < 1) return false;
    static const unsigned days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    unsigned limit = days[month - 1];
    if (month == 2 && (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))) limit = 29;
    return day <= limit;
}

bool valid_version(const XjVersion &version)
{
    if (version.x3_mday == 0) return true;
    unsigned month = version.x3_mday % 100;
    return version.x3_mday <= 9999 && month >= 1 && month <= 12;
}

bool valid_extended_version(const XjVersion &version)
{
    return version.x3_mday != 0 && valid_version(version);
}

int compare_versions(const XjVersion &left, const XjVersion &right)
{
    if (left.x3_major != right.x3_major) return left.x3_major < right.x3_major ? -1 : 1;
    if (left.x3_minor != right.x3_minor) return left.x3_minor < right.x3_minor ? -1 : 1;
    if (left.x3_mday != right.x3_mday) return left.x3_mday < right.x3_mday ? -1 : 1;
    if (left.patch != right.patch) return left.patch < right.patch ? -1 : 1;
    return 0;
}

void format_version(const XjVersion &version, char *output, size_t capacity)
{
    if (version.x3_mday == 0)
    {
        snprintf(output, capacity, "%u.%u.0", version.x3_major, version.x3_minor);
        return;
    }
    snprintf(output, capacity, "%u.%u.%04u-%02u", version.x3_major, version.x3_minor,
             version.x3_mday, version.patch);
}

const char *skip_version_prefix(const char *text)
{
    if (!text) return nullptr;
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n' || *text == '"') ++text;
    return text;
}

bool parse_digits(const char **cursor, unsigned *output, char delimiter)
{
    const char *text = *cursor;
    if (*text < '0' || *text > '9') return false;
    unsigned value = 0;
    while (*text >= '0' && *text <= '9')
    {
        unsigned digit = (unsigned)(*text - '0');
        if (value > (0xffffffffu - digit) / 10) return false;
        value = value * 10 + digit;
        ++text;
    }
    if (delimiter != '\0')
    {
        if (*text != delimiter) return false;
        ++text;
    }
    *cursor = text;
    *output = value;
    return true;
}

bool parse_system_version(const char *text, XjVersion *output)
{
    text = skip_version_prefix(text);
    if (!text) return false;
    XjVersion version = {};
    if (!parse_digits(&text, &version.x3_major, '.') ||
        !parse_digits(&text, &version.x3_minor, '.') ||
        !parse_digits(&text, &version.x3_mday, '\0')) return false;
    if (*text == '-')
    {
        ++text;
        unsigned suffix = 0;
        if (!parse_digits(&text, &suffix, '\0')) return false;
        if (version.x3_mday == 0)
        {
            // The first Singularity release used X.X.0-YYYYMMDD. Its date
            // suffix is legacy release metadata, not the new -VV patch.
            if (!valid_release_date(suffix)) return false;
            version.patch = 0;
        }
        else version.patch = suffix;
    }
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n' || *text == '"') ++text;
    if (*text != '\0' && *text != ',' && *text != '}') return false;
    if (!valid_version(version)) return false;
    *output = version;
    return true;
}

bool parse_release_date(const char *text, unsigned *output)
{
    text = skip_version_prefix(text);
    if (!text) return false;
    unsigned value = 0;
    for (unsigned i = 0; i < 8; ++i)
    {
        if (text[i] < '0' || text[i] > '9') return false;
        value = value * 10 + (unsigned)(text[i] - '0');
    }
    if (!valid_release_date(value)) return false;
    *output = value;
    return true;
}

bool current_version(XjVersion *output, unsigned *release_date)
{
    char text[2048];
    size_t used = 0;
    if (!read_all_file("/config/system/system-info.json", text, sizeof(text), &used)) return false;
    const char *key = "system_version";
    const char *found = strstr(text, key);
    if (!found) return false;
    found = strchr(found, ':');
    if (!found || !parse_system_version(found + 1, output)) return false;
    unsigned parsed_release_date = 0;
    if (release_date) *release_date = 0;
    found = strstr(text, "system_release_date");
    if (!found) return true;
    found = strchr(found, ':');
    if (!found || !parse_release_date(found + 1, &parsed_release_date)) return false;
    if (release_date) *release_date = parsed_release_date;
    return true;
}

bool copy_stream(const char *source, const char *destination, mode_t mode)
{
    int input = open(source, O_RDONLY | O_NOFOLLOW);
    if (input < 0) return false;
    int output = open(destination, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, mode ? mode : 0644);
    if (output < 0) { close(input); return false; }
    char buffer[64 * 1024];
    bool success = true;
    for (;;)
    {
        ssize_t got = read(input, buffer, sizeof(buffer));
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) { success = false; break; }
        if (!got) break;
        size_t offset = 0;
        while (offset < (size_t)got)
        {
            ssize_t wrote = write(output, buffer + offset, (size_t)got - offset);
            if (wrote < 0 && errno == EINTR) continue;
            if (wrote <= 0) { success = false; break; }
            offset += (size_t)wrote;
        }
        if (!success) break;
    }
    if (fchmod(output, mode ? mode : 0644) < 0) success = false;
    if (close(input) < 0 || close(output) < 0) success = false;
    return success;
}

bool remove_existing(const char *path)
{
    struct stat info = {};
    if (lstat(path, &info) < 0) return errno == ENOENT;
    if (S_ISDIR(info.st_mode)) return false;
    return unlink(path) == 0;
}

bool copy_entry(const char *source_root, const char *relative, const char *destination_root)
{
    char source[PATH_BYTES], destination[PATH_BYTES];
    if (!path_join(source, sizeof(source), source_root, relative) ||
        !path_join(destination, sizeof(destination), destination_root, relative)) return false;
    struct stat info = {};
    if (lstat(source, &info) < 0) return false;
    char parent[PATH_BYTES];
    snprintf(parent, sizeof(parent), "%s", destination);
    char *slash = strrchr(parent, '/');
    if (slash) { *slash = '\0'; if (!ensure_directory(parent)) return false; }
    if (S_ISDIR(info.st_mode)) return ensure_directory(destination) && chmod(destination, info.st_mode & 07777) == 0;
    struct stat existing = {};
    if (lstat(destination, &existing) == 0 && S_ISDIR(existing.st_mode)) return false;
    if (!remove_existing(destination)) return false;
    if (S_ISREG(info.st_mode)) return copy_stream(source, destination, info.st_mode & 07777);
    if (S_ISLNK(info.st_mode))
    {
        char link[PATH_BYTES];
        ssize_t length = readlink(source, link, sizeof(link) - 1);
        if (length <= 0 || link[0] == '/' || length >= (ssize_t)sizeof(link) - 1) return false;
        link[length] = '\0';
        return symlink(link, destination) == 0;
    }
    return false;
}

bool validate_tree(const char *source_root, const char *relative)
{
    char source[PATH_BYTES];
    if (!path_join(source, sizeof(source), source_root, relative)) return false;
    DIR *directory = opendir(source);
    if (!directory) return false;
    struct dirent *entry;
    while ((entry = readdir(directory)) != nullptr)
    {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        char child[PATH_BYTES];
        int written = relative[0] ? snprintf(child, sizeof(child), "%s/%s", relative, entry->d_name) :
                                   snprintf(child, sizeof(child), "%s", entry->d_name);
        if (written < 0 || (size_t)written >= sizeof(child)) { closedir(directory); return false; }
        struct stat info = {};
        char child_source[PATH_BYTES];
        if (!path_join(child_source, sizeof(child_source), source_root, child) || lstat(child_source, &info) < 0)
        {
            closedir(directory); return false;
        }
        size_t length = strlen(child);
        if (length > 4 && !strcmp(child + length - 4, ".dis"))
        {
            char original[PATH_BYTES];
            if (!S_ISREG(info.st_mode) || info.st_size != 0 || !update_path_allowed(child) ||
                length - 4 >= sizeof(original)) { closedir(directory); return false; }
            memcpy(original, child, length - 4);
            original[length - 4] = '\0';
            if (!update_path_allowed(original)) { closedir(directory); return false; }
            continue;
        }
        bool configuration_parent = !strcmp(child, "config") && S_ISDIR(info.st_mode);
        if (!update_path_allowed(child) && !configuration_parent) { closedir(directory); return false; }
        if (S_ISDIR(info.st_mode))
        {
            if (!validate_tree(source_root, child)) { closedir(directory); return false; }
        }
        else if (S_ISLNK(info.st_mode))
        {
            char link[PATH_BYTES];
            ssize_t link_length = readlink(child_source, link, sizeof(link) - 1);
            if (link_length <= 0 || link_length >= (ssize_t)sizeof(link) - 1 || link[0] == '/')
            {
                closedir(directory); return false;
            }
        }
        else if (!S_ISREG(info.st_mode))
        {
            closedir(directory); return false;
        }
    }
    closedir(directory);
    return true;
}

bool apply_tree(const char *source_root, const char *relative, unsigned *changed, unsigned *deleted)
{
    char source[PATH_BYTES];
    if (!path_join(source, sizeof(source), source_root, relative)) return false;
    DIR *directory = opendir(source);
    if (!directory) return false;
    struct dirent *entry;
    while ((entry = readdir(directory)) != nullptr)
    {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        char child[PATH_BYTES];
        int written = relative[0] ? snprintf(child, sizeof(child), "%s/%s", relative, entry->d_name) :
                                   snprintf(child, sizeof(child), "%s", entry->d_name);
        if (written < 0 || (size_t)written >= sizeof(child)) { closedir(directory); return false; }
        struct stat info = {};
        char child_source[PATH_BYTES];
        if (!path_join(child_source, sizeof(child_source), source_root, child) || lstat(child_source, &info) < 0)
        {
            closedir(directory); return false;
        }
        size_t length = strlen(child);
        if (length > 4 && !strcmp(child + length - 4, ".dis"))
        {
            if (!S_ISREG(info.st_mode) || info.st_size != 0 || !update_path_allowed(child))
            {
                closedir(directory); return false;
            }
            child[length - 4] = '\0';
            if (!update_path_allowed(child)) { closedir(directory); return false; }
            char destination[PATH_BYTES];
            if (!path_join(destination, sizeof(destination), "/", child) || !remove_existing(destination))
            {
                closedir(directory); return false;
            }
            (*deleted)++;
            continue;
        }
        bool configuration_parent = !strcmp(child, "config") && S_ISDIR(info.st_mode);
        if (!update_path_allowed(child) && !configuration_parent) { closedir(directory); return false; }
        if (S_ISDIR(info.st_mode))
        {
            if (!configuration_parent && !copy_entry(source_root, child, "/"))
            {
                closedir(directory); return false;
            }
            if (!apply_tree(source_root, child, changed, deleted)) { closedir(directory); return false; }
        }
        else if (S_ISREG(info.st_mode) || S_ISLNK(info.st_mode))
        {
            if (!copy_entry(source_root, child, "/")) { closedir(directory); return false; }
            (*changed)++;
        }
        else { closedir(directory); return false; }
    }
    closedir(directory);
    return true;
}

bool extract_and_apply(const char *package)
{
    XjVersion current = {};
    unsigned current_release_date = 0;
    if (!current_version(&current, &current_release_date))
    {
        set_notice(tr("updater.invalid_current_version", "无法读取当前系统版本")); return false;
    }
    int input = open(package, O_RDONLY | O_NOFOLLOW);
    if (input < 0) { set_notice(tr("updater.open_failed", "无法打开更新包")); return false; }
    unsigned char header[XUP_HEADER_BYTES] = {};
    if (!read_exact(input, header, XUP_LEGACY_HEADER_BYTES) || memcmp(header, MAGIC, sizeof(MAGIC)))
    {
        close(input); set_notice(tr("updater.invalid_header", "更新包文件头无效")); return false;
    }
    unsigned target_release_date = (unsigned)header[4] | ((unsigned)header[5] << 8) |
                                   ((unsigned)header[6] << 16) | ((unsigned)header[7] << 24);
    ssize_t extension_bytes = read_available(input, header + XUP_LEGACY_HEADER_BYTES,
                                             XUP_HEADER_BYTES - XUP_LEGACY_HEADER_BYTES);
    bool legacy_header = extension_bytes >= (ssize_t)sizeof(SEVEN_ZIP_MAGIC) &&
                         memcmp(header + XUP_LEGACY_HEADER_BYTES, SEVEN_ZIP_MAGIC,
                                sizeof(SEVEN_ZIP_MAGIC)) == 0;
    bool extended_header = false;
    XjVersion target = {};
    if (!legacy_header && extension_bytes == (ssize_t)(XUP_HEADER_BYTES - XUP_LEGACY_HEADER_BYTES))
    {
        target.x3_major = (unsigned)header[8] | ((unsigned)header[9] << 8) |
                          ((unsigned)header[10] << 16) | ((unsigned)header[11] << 24);
        target.x3_minor = (unsigned)header[12] | ((unsigned)header[13] << 8) |
                          ((unsigned)header[14] << 16) | ((unsigned)header[15] << 24);
        target.x3_mday = (unsigned)header[16] | ((unsigned)header[17] << 8) |
                         ((unsigned)header[18] << 16) | ((unsigned)header[19] << 24);
        target.patch = (unsigned)header[20] | ((unsigned)header[21] << 8) |
                       ((unsigned)header[22] << 16) | ((unsigned)header[23] << 24);
        extended_header = valid_extended_version(target);
    }
    if ((!legacy_header && !extended_header) || !valid_release_date(target_release_date))
    {
        close(input); set_notice(tr("updater.invalid_header", "更新包文件头无效")); return false;
    }
    if (legacy_header)
    {
        if (current.x3_mday == 0 &&
            !memcmp(header + XUP_LEGACY_HEADER_BYTES, SEVEN_ZIP_MAGIC, sizeof(SEVEN_ZIP_MAGIC)) &&
            current_release_date != 0 && target_release_date > current_release_date)
        {
            if (lseek(input, XUP_LEGACY_HEADER_BYTES, SEEK_SET) < 0)
            {
                close(input); set_notice(tr("updater.invalid_header", "更新包文件头无效")); return false;
            }
        }
        else
        {
            close(input); set_notice(tr("updater.not_newer", "更新包版本不高于当前版本")); return false;
        }
    }
    else if (compare_versions(target, current) <= 0)
    {
        close(input); set_notice(tr("updater.not_newer", "更新包版本不高于当前版本")); return false;
    }
    char temporary_root[PATH_BYTES], archive_path[PATH_BYTES];
    snprintf(temporary_root, sizeof(temporary_root), "/tmp/xj380-update-%llu", (unsigned long long)getpid());
    if (mkdir(temporary_root, 0700) < 0) { close(input); set_notice(tr("updater.temp_failed", "无法创建临时目录")); return false; }
    TemporaryDirectoryGuard temporary_cleanup(temporary_root);
    snprintf(archive_path, sizeof(archive_path), "%s/payload.7z", temporary_root);
    int archive = open(archive_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (archive < 0) { close(input); set_notice(tr("updater.temp_failed", "无法创建临时文件")); return false; }
    char buffer[64 * 1024];
    bool copied = true;
    for (;;)
    {
        ssize_t got = read(input, buffer, sizeof(buffer));
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) { copied = false; break; }
        if (!got) break;
        size_t offset = 0;
        while (offset < (size_t)got)
        {
            ssize_t wrote = write(archive, buffer + offset, (size_t)got - offset);
            if (wrote < 0 && errno == EINTR) continue;
            if (wrote <= 0) { copied = false; break; }
            offset += (size_t)wrote;
        }
        if (!copied) break;
    }
    close(input); close(archive);
    if (!copied) { set_notice(tr("updater.read_failed", "读取更新包失败")); return false; }
    char extracted[PATH_BYTES];
    snprintf(extracted, sizeof(extracted), "%s/files", temporary_root);
    char error[256] = {};
    if (xa_extract_archive(archive_path, extracted, error, sizeof(error)) != 0)
    {
        set_notice(error[0] ? error : tr("updater.extract_failed", "解压更新包失败")); return false;
    }
    if (!validate_tree(extracted, ""))
    {
        set_notice(tr("updater.apply_failed", "复制更新文件失败")); return false;
    }
    if (xapi_RequestFileAccess("/", XFA_WRITE | XFA_CREATE | XFA_REMOVE) < 0)
    {
        set_notice(tr("updater.permission_denied", "没有写入系统文件的权限")); return false;
    }
    unsigned changed = 0, deleted = 0;
    if (!apply_tree(extracted, "", &changed, &deleted))
    {
        set_notice(tr("updater.apply_failed", "复制更新文件失败")); return false;
    }
    char current_text[64], target_text[64], result[256];
    format_version(current, current_text, sizeof(current_text));
    if (legacy_header)
        snprintf(target_text, sizeof(target_text), "legacy-%u", target_release_date);
    else
        format_version(target, target_text, sizeof(target_text));
    snprintf(result, sizeof(result), "%s %s -> %s, %s %u, %s %u",
             tr("updater.completed", "更新完成"), current_text, target_text,
             tr("updater.changed", "覆盖"), changed, tr("updater.deleted", "显式删除"), deleted);
    set_notice(result);
    return true;
}

void redraw()
{
    xapi_DrawRect(window_handle, 0, 0, 719, 419, 0xf4f7fbff, true);
    xapi_DrawRect(window_handle, 0, 0, 719, 82, 0x1769aaff, true);
    xapi_DrawTextTop(window_handle, 24, 20, (char *)tr("updater.title", "系统更新"), 24, 0xffffffff);
    xapi_DrawTextTop(window_handle, 24, 52, (char *)tr("updater.subtitle", "使用 XUP 增量更新包升级 XJ380"), 11, 0xe5f2ffff);
    xapi_DrawRect(window_handle, 24, 112, 696, 280, 0xffffffff, true);
    xapi_DrawTextTop(window_handle, 48, 136, (char *)(package_path[0] ? package_path :
                                                     tr("updater.choose_package_hint", "请选择 .xup 更新包")), 12, 0x26374aff);
    if (notice[0]) xapi_DrawTextTop(window_handle, 48, 190, notice, 11, 0x38566fff);
    xapi_Button(window_handle, BUTTON_OPEN, 48, 320, (char *)tr("updater.choose", "选择更新包"));
    xapi_Button(window_handle, BUTTON_APPLY, 220, 320, (char *)tr("updater.apply", "安装更新"));
    xapi_Button(window_handle, BUTTON_CLOSE, 590, 320, (char *)tr("updater.close", "关闭"));
    xapi_RefreshWindow(window_handle);
}

void message(UINT64 type, UINT64 high, UINT64)
{
    if (type == MSG_CLOSE || (type == MSG_CRL && high == BUTTON_CLOSE))
    {
        running = false;
        xapi_CloseWindow(window_handle);
    }
    else if (type == MSG_CRL && high == BUTTON_OPEN)
    {
        char selected[PATH_BYTES] = {};
        INT64 result = (INT64)xapi_FileDialog(XAPI_FILE_DIALOG_OPEN,
                                              (char *)tr("updater.choose_package", "选择 XUP 更新包"),
                                              (char *)"/", selected, sizeof(selected));
        if (result >= 0 && selected[0])
        {
            snprintf(package_path, sizeof(package_path), "%s", selected);
            set_notice(tr("updater.package_selected", "已选择更新包"));
            redraw();
        }
    }
    else if (type == MSG_CRL && high == BUTTON_APPLY)
    {
        if (!package_path[0]) set_notice(tr("updater.choose_first", "请先选择更新包"));
        else extract_and_apply(package_path);
        redraw();
    }
}
} // namespace

extern "C" int main(int argc, char **argv, char **)
{
    language = xapi_GetLanguage();
    if (argc > 1 && argv != nullptr && argv[1] != nullptr && argv[1][0] != '\0')
    {
        if (strlen(argv[1]) >= sizeof(package_path)) return 1;
        snprintf(package_path, sizeof(package_path), "%s", argv[1]);
        auto_apply = argc > 2 && argv[2] != nullptr && !strcmp(argv[2], "--install");
    }
    XWINDOW description = {720, 420, (char *)tr("updater.title", "系统更新"), XWIN_NORMAL | XWIN_CLIENT_CLOSE_REQUEST};
    xapi_CreateWindow(&window_handle, &description);
    if (!window_handle) return 1;
    SetMsgPrcor(window_handle, message);
    redraw();
    if (auto_apply)
    {
        auto_apply = false;
        xapi_Sleep(50);
        extract_and_apply(package_path);
        redraw();
    }
    while (running) xapi_Sleep(25);
    return 0;
}
