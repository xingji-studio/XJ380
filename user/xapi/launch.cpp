#include "./include/xlaunch.h"
#include "./include/xtuiapi.h"
#include "./include/string.h"
#include "./include/xposix/errno.h"
#include "./include/xshortcut.h"
#include "./include/xpermissions.h"
#include <sys/stat.h>

static int64_t launch_shortcut(char *path, char *argv[])
{
    char target[XJ380_SHORTCUT_PATH_MAX];
    int result = xj380_resolve_shortcut(path, target, sizeof(target));
    if (result < 0) return result;
    struct stat info = {};
    if (stat(target, &info) < 0) return -errno;
    if (S_ISDIR(info.st_mode))
    {
        char *args[] = {target, NULL};
        return xj380_launch_desktop_entry((char *)"/apps/system/fmanager/fmanager.elf", args);
    }
    if (xj380_auto_file_access(target, XFA_READ) < 0) return -errno;
    const char *extension = strrchr(target, '.');
    if (extension && (!strcasecmp(extension, ".zip") || !strcasecmp(extension, ".tar")))
    {
        char *args[] = {(char *)"/apps/system/xarchive/xarchive.elf", target, NULL};
        return xj380_launch_desktop_entry(args[0], args);
    }
    bool executable = extension && (!strcasecmp(extension, ".elf") || !strcasecmp(extension, ".epf"));
    return xj380_launch_desktop_entry(target, executable ? argv : NULL);
}

extern "C" int64_t xj380_launch_desktop_entry(char *path, char *argv[])
{
    if (!path) return -EINVAL;
    if (xj380_is_shortcut(path)) return launch_shortcut(path, argv);
    static const char *components[] = {
        "/apps/system/login/login.elf",
        "/apps/system/desktop/desktop.elf",
        "/apps/system/dock/dock.elf",
        "/apps/system/ctrlmenu/ctrlmenu.elf",
        "/apps/system/launcher/launcher.elf",
        "/apps/system/elfrun/elfrun.elf",
        "/apps/system/fmanager/fmanager.elf",
        "/apps/system/shortcutprops/shortcutprops.elf",
        "/apps/system/taskmgr/taskmgr.elf",
        "/apps/system/netcfg/netcfg.elf",
        "/apps/xingji-pinyin/settings.elf",
    };
    for (const char *component : components)
        if (!strcmp(path, component)) return (int64_t)xapi_SpawnInherited(path, argv);

    const char *extension = strrchr(path, '.');
    if (argv || (extension && (!strcasecmp(extension, ".elf") || !strcasecmp(extension, ".epf"))))
        return (int64_t)xapi_RunArgs(path, argv);
    xapi_Run(path); // Document association launches also always start a Visitor.
    return 0;
}
