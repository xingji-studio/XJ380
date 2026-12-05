// SPDX-License-Identifier: Apache-2.0
#include "linux_apps.h"
#include "../linux_gui/desktop_entry.h"
#include "../shell/command_parse.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

namespace
{
constexpr size_t limit = 512, root_limit = 16, path_capacity = sizeof(LauncherLinuxApp::path);
constexpr const char *default_data_dirs = "/usr/local/share:/usr/share";
LauncherLinuxApp apps[limit];
char ids[limit][path_capacity], icons[limit][path_capacity], resolved_icons[limit][path_capacity];
bool icon_checked[limit];
char roots[root_limit][path_capacity];
size_t app_count, id_count, root_count, visited;
const char *locale, *exec_path, *user_home;

bool regular(const char *path)
{
    struct stat info = {};
    return stat(path, &info) == 0 && S_ISREG(info.st_mode);
}

bool executable(const char *path, void *) { return regular(path) && access(path, X_OK) == 0; }

bool png_icon(const char *path)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat info = {};
    unsigned char header[24];
    bool valid = fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_size >= 33 &&
                 info.st_size <= 2 * 1024 * 1024 && read(fd, header, sizeof(header)) == sizeof(header);
    close(fd);
    static const unsigned char png_header[] = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    if (!valid || memcmp(header, png_header, sizeof(png_header))) return false;
    auto dimension = [&](unsigned offset) {
        return (uint32_t(header[offset]) << 24) | (uint32_t(header[offset + 1]) << 16) |
               (uint32_t(header[offset + 2]) << 8) | header[offset + 3];
    };
    unsigned width = dimension(16), height = dimension(20);
    return width && width <= 512 && height && height <= 512;
}

bool suffix(const char *name, const char *extension)
{
    size_t size = strlen(name), end = strlen(extension);
    return size >= end && !strcmp(name + size - end, extension);
}

bool join(char (&out)[path_capacity], const char *parent, const char *name)
{
    int length = snprintf(out, sizeof(out), "%s%s%s", parent, parent[strlen(parent) - 1] == '/' ? "" : "/", name);
    return length > 0 && size_t(length) < sizeof(out);
}

bool remember(const char *relative)
{
    char id[path_capacity];
    strcpy(id, relative);
    for (char *ch = id; *ch; ++ch)
        if (*ch == '/') *ch = '-';
    for (size_t i = 0; i < id_count; ++i)
        if (!strcmp(ids[i], id)) return false;
    if (id_count == limit) return false;
    strcpy(ids[id_count++], id);
    return true;
}

void inspect(const char *path, const char *relative)
{
    // Record the ID before applying visibility rules: a hidden user entry masks its system counterpart.
    if (!remember(relative)) return;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return;
    struct stat info = {};
    char text[16384];
    size_t used = 0;
    bool valid = fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0 &&
                 info.st_size <= int64_t(sizeof(text));
    while (valid && used < size_t(info.st_size))
    {
        ssize_t count = read(fd, text + used, size_t(info.st_size) - used);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { valid = false; break; }
        used += size_t(count);
    }
    close(fd);
    linuxgui::DesktopEntry entry;
    if (!valid || !entry.parse(text, used, locale) || !entry.shown()) return;
    char storage[16384], resolved[4096];
    char *argv[128];
    const char *cwd = entry.directory[0] ? entry.directory : user_home;
    if (!entry.arguments(path, nullptr, storage, sizeof(storage), argv, 128) ||
        (entry.try_exec[0] && !shell_resolve_command(entry.try_exec, exec_path, cwd, resolved,
                                                    sizeof(resolved), executable, nullptr))) return;

    auto &app = apps[app_count];
    strcpy(app.path, path);
    strcpy(app.name, entry.display_name());
    strcpy(app.default_name, entry.name);
    strcpy(app.keywords, entry.keywords);
    icons[app_count][0] = 0;
    if (strlen(entry.icon) < sizeof(icons[0])) strcpy(icons[app_count], entry.icon);
    icon_checked[app_count++] = false;
}

void scan(const char *directory, size_t prefix, unsigned depth)
{
    DIR *dir = opendir(directory);
    if (!dir) return;
    while (id_count < limit && visited < limit * 8)
    {
        const dirent *node = readdir(dir);
        if (!node) break;
        ++visited;
        if (node->d_name[0] == '.') continue;
        char path[path_capacity];
        if (!join(path, directory, node->d_name)) continue;
        unsigned type = node->d_type;
        if (type == DT_UNKNOWN)
        {
            struct stat info = {};
            if (lstat(path, &info) < 0) continue;
            type = S_ISDIR(info.st_mode) ? DT_DIR : S_ISREG(info.st_mode) ? DT_REG :
                   S_ISLNK(info.st_mode) ? DT_LNK : DT_UNKNOWN;
        }
        // Only recurse into real directories, not symlinks that may loop out of the application tree.
        if (type == DT_DIR && depth < 6) scan(path, prefix, depth + 1);
        else if ((type == DT_REG || (type == DT_LNK && regular(path))) && suffix(node->d_name, ".desktop"))
            inspect(path, path + prefix);
    }
    closedir(dir);
}

void add_root(const char *root, size_t length)
{
    while (length > 1 && root[length - 1] == '/') --length;
    if (!length || root[0] != '/' || length >= path_capacity || root_count == root_limit) return;
    for (size_t i = 0; i < root_count; ++i)
        if (strlen(roots[i]) == length && !memcmp(roots[i], root, length)) return;
    memcpy(roots[root_count], root, length);
    roots[root_count++][length] = 0;
}

bool icon_path(char (&out)[path_capacity], const char *root, const char *dir, const char *name)
{
    int length = snprintf(out, sizeof(out), "%s/%s/%s%s", root, dir, name, suffix(name, ".png") ? "" : ".png");
    return length > 0 && size_t(length) < sizeof(out) && png_icon(out);
}
}

extern "C" const LauncherLinuxApp *launcher_linux_apps(const char *home, const char *data_home,
                                                       const char *data_dirs, const char *path, int language,
                                                       size_t *count)
{
    app_count = id_count = root_count = visited = 0;
    locale = linuxgui::desktop_locale(language);
    user_home = home && home[0] == '/' ? home : "/";
    exec_path = path && *path ? path : "/usr/local/bin:/usr/bin:/bin";
    char local[path_capacity];
    if (data_home && data_home[0] == '/') add_root(data_home, strlen(data_home));
    else if (join(local, user_home, ".local/share")) add_root(local, strlen(local));
    if (!data_dirs || !*data_dirs) data_dirs = default_data_dirs;
    for (const char *next = data_dirs; *next && root_count < root_limit;)
    {
        const char *end = strchr(next, ':');
        add_root(next, end ? size_t(end - next) : strlen(next));
        if (!end) break;
        next = end + 1;
    }
    for (size_t i = 0; i < root_count; ++i)
    {
        char directory[path_capacity];
        if (join(directory, roots[i], "applications")) scan(directory, strlen(directory) + 1, 0);
    }
    *count = app_count;
    return apps;
}

extern "C" const char *launcher_linux_icon(size_t index)
{
    if (index >= app_count) return nullptr;
    auto &out = resolved_icons[index];
    if (icon_checked[index]) return out[0] ? out : nullptr;
    icon_checked[index] = true;
    out[0] = 0;
    const char *name = icons[index];
    if (!*name) return nullptr;
    if (name[0] == '/')
    {
        if (!suffix(name, ".png") || !png_icon(name)) return nullptr;
        strcpy(out, name);
        return out;
    }
    if (strchr(name, '/')) return nullptr;
    const char *locations[] = {"icons/hicolor/16x16/apps", "icons/hicolor/22x22/apps", "icons/hicolor/24x24/apps",
                               "icons/hicolor/32x32/apps", "icons/hicolor/48x48/apps", "icons/hicolor/64x64/apps",
                               "icons/hicolor/128x128/apps", "icons/hicolor/256x256/apps", "pixmaps"};
    for (const char *location : locations)
        for (size_t i = 0; i < root_count; ++i)
            if (icon_path(out, roots[i], location, name)) return out;
    out[0] = 0;
    return nullptr;
}
