// Manual guest-side security smoke test. Run only in a disposable test image.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include <x3api.h>

static char report[4096];
static int  used, failures;

static void check(const char *name, bool passed)
{
    used += snprintf(report + used, sizeof(report) - used, "%s: %s\n", name, passed ? "PASS" : "FAIL");
    if (!passed) ++failures;
}

int main()
{
    int         fd;
    const char *paths[] = {"/settings.json", "/SETTINGS.JSON", "/SETTIN~1.JSO", "/settings.json.ime-backup"};
    for (const char *path : paths)
    {
        fd = open(path, O_RDONLY);
        check(path, fd < 0);
        if (fd >= 0) close(fd);
        fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
        check("POSIX truncate protected file", fd < 0);
        if (fd >= 0) close(fd);
        XFILE *file = xapi_OpenFile((char *)path);
        check("XAPI open protected file", !file);
        if (file) xapi_CloseFile(file);
        char byte = 'x';
        check("XAPI read protected file", (INT64)xapi_ReadFile((char *)path, &byte, 1, 0) < 0);
        check("XAPI write protected file", (INT64)xapi_WriteFile((char *)path, &byte, 1, 0) < 0);
    }
    fd = open("/apps/system/ctrlmenu.elf", O_WRONLY | O_TRUNC);
    check("manager executable write", fd < 0);
    if (fd >= 0) close(fd);
    check("shadow apps directory", symlink("/users", "/apps") < 0);
    check("shadow manager directory", symlink("/users", "/apps/system") < 0);

    const char *source = "/users/ime-probe-source";
    fd = open(source, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd >= 0) { write(fd, "unchanged", 9); close(fd); }
    check("rename destination protected", rename(source, "/settings.json") < 0);
    check("renameat short destination protected", renameat(AT_FDCWD, source, AT_FDCWD, "/SETTIN~1.JSO") < 0);
    check("XAPI rename destination protected", (INT64)xapi_RenameFile((char *)source, (char *)"/settings.json") < 0);
    char original[10] = {};
    fd = open(source, O_RDONLY);
    check("failed renames preserve source", fd >= 0 && read(fd, original, 9) == 9 && !strcmp(original, "unchanged"));
    if (fd >= 0) close(fd);

    XImeState before = {}, after = {};
    before.size = after.size = sizeof(before);
    before.version = after.version = XIME_ABI_VERSION;
    check("get state", xapi_ImeGetState(&before) == 0);
    XImeRegistration registration = {};
    registration.size             = sizeof(registration);
    registration.version          = XIME_ABI_VERSION;
    strcpy(registration.id, "test.registration");
    strcpy(registration.name, "Registration test");
    check("registration", xapi_ImeRegister(&registration) == 0);
    check("idempotent registration", xapi_ImeRegister(&registration) == 0);
    check("registration preserves active", xapi_ImeGetState(&after) == 0 && !strcmp(before.active, after.active));
    fd = open("/settings.json", O_RDONLY);
    check("registration grants no file access", fd < 0);
    if (fd >= 0) close(fd);
    XImeSession session = {};
    session.size        = sizeof(session);
    session.version     = XIME_ABI_VERSION;
    check("ordinary process cannot attach", xapi_ImeAttach(&session) == -EPERM);
    XImeSelect select = {};
    select.size       = sizeof(select);
    select.version    = XIME_ABI_VERSION;
    check("ordinary process cannot select", xapi_ImeSetActive(&select) == -EPERM);
    strcpy(select.id, "test.registration");
    check("ordinary process cannot unregister", xapi_ImeUnregister(&select) == -EPERM);
    used += snprintf(report + used, sizeof(report) - used, "failures=%d\n", failures);
    fd    = open("/users/ime-probe.txt", O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd >= 0)
    {
        write(fd, report, used);
        close(fd);
    }
    xapi_OutputSerial(report);
    return failures ? 1 : 0;
}
