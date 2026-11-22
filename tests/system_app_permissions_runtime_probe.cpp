// Disposable QEMU fixture. Build with PROBE_KIND=0 (login driver), 1 (system
// child), 2 (ordinary child), 3 (root-installed child) and 4 (ordinary exec
// driver); never stage in release images. Kind 0 links the regular GUI XAPI runtime.
#include <libsys.h>
#include <permission_types.h>
#include <file_access.h>

#ifndef PROBE_KIND
#define PROBE_KIND 0
#endif

using Word = unsigned long long;
static unsigned failures;

static long call(Word number, Word first = 0, Word second = 0, Word third = 0, Word fourth = 0)
{
    register Word r10 asm("r10") = fourth;
    asm volatile("syscall" : "+a"(number) : "D"(first), "S"(second), "d"(third), "r"(r10) :
                 "rcx", "r11", "cc", "memory");
    return long(number);
}

static void check(const char *name, bool passed)
{
    char line[192];
    const char *prefix = passed ? "SYSAPP_VFS PASS " : "SYSAPP_VFS FAIL ";
    unsigned length = 0;
    while (*prefix) line[length++] = *prefix++;
    while (*name && length + 2 < sizeof(line)) line[length++] = *name++;
    line[length++] = '\n';
    line[length] = 0;
    call(XAPI_OUTPUT_SERIAL, Word(line));
    if (!passed) ++failures;
}

static unsigned mask()
{
    UserPermisson permissions = {};
    return call(XAPI_GET_CURRENT_PERMISSIONS, Word(&permissions)) == 0 ?
        user_permission_mask(permissions) : 255;
}

static long query(const char *path, Word access)
{
    return call(XAPI_QUERY_FILE_ACCESS, Word(path), access);
}

static bool readable(const char *path)
{
    long descriptor = call(SYS_OPEN, Word(path), 0);
    if (descriptor < 0) return false;
    char byte;
    bool result = call(SYS_READ, descriptor, Word(&byte), 1) == 1;
    call(SYS_CLOSE, descriptor);
    return result;
}

#if PROBE_KIND == 0
extern "C" Word xapi_UserLogin(char *username, char *password);

static void launch(const char *name, const char *path)
{
    long child = call(XAPI_RUN_ARGS, Word(path));
    int status = -1;
    check(name, child > 0 && call(SYS_WAIT4, child, Word(&status)) == child && status == 0);
}
#endif

extern "C" [[noreturn]] __attribute__((force_align_arg_pointer)) void _start()
{
#if PROBE_KIND == 0
    check("boot-session-keeps-admin", mask() == 124);
    check("admin-root-list-uses-sv", query("/", XFA_LIST) == 0);
    // Admin has no SR: success requires the selected-image loading scope.
    launch("system-child-from-admin", "/apps/system/permissions-probe/probe.elf");
    launch("ordinary-child", "/apps/permissions-probe/probe.elf");
    launch("ordinary-exec-enters-system-image", "/apps/permissions-probe/exec.elf");
    launch("root-installed-child", "/root-permissions-probe.elf");
    check("driver-explicit-downgrade", call(XAPI_LIFT_PERMISSIONS, XUT_Visitor) == 0 && mask() == 96);
    launch("system-child-from-visitor", "/apps/system/permissions-probe/probe.elf");
    check("child-launch-does-not-grant-caller-nv", mask() == 96);
    check("driver-own-image-readable", readable("/apps/system/login/login.elf"));
    check("visitor-session-login", xapi_UserLogin(const_cast<char *>("vfsprobe"), const_cast<char *>("test")) == 0);
    launch("system-child-with-visitor-account", "/apps/system/permissions-probe/probe.elf");
    check("ordinary-calendar-gui-launch", call(XAPI_RUN_ARGS, Word("/apps/system/calendar/calendar.elf")) > 0);
    call(XAPI_OUTPUT_SERIAL, Word(failures ? "SYSAPP_VFS COMPLETE FAIL\n" : "SYSAPP_VFS COMPLETE PASS\n"));
    call(SYS_EXIT_GROUP, failures ? 1 : 0);
#else
    const unsigned expected = PROBE_KIND == 1 ? 104 : 96;
    check(PROBE_KIND == 1 ? "system-child-default-104" : "ordinary-child-default-96", mask() == expected);
    check("root-list-needs-sv", query("/", XFA_LIST) == XPERM_SV);
    check("normalized-root-needs-sv", query("/tmp/..", XFA_LIST) == XPERM_SV);
    check("root-dir-raw-read-denied", call(SYS_OPEN, Word("/"), 0) == -13);
#if PROBE_KIND == 1
    check("system-child-custom-uid", call(102) != 0 && call(102) != 65534);
    check("own-system-data-readable", readable("/apps/system/permissions-probe/owned.txt"));
    check("other-system-image-still-needs-sr", query("/apps/system/shell/shell.elf", XFA_READ) == XPERM_SR);
    check("other-system-image-raw-read-denied", call(SYS_OPEN, Word("/apps/system/shell/shell.elf"), 0) == -13);
    check("ordinary-root-child-uses-nv", readable("/ordinary-probe.txt"));
    check("new-root-child-preflight-no-sw", query("/new-permissions-probe.txt", XFA_WRITE | XFA_CREATE) == 0);
    check("system-child-explicit-downgrade", call(XAPI_LIFT_PERMISSIONS, XUT_Visitor) == 0 && mask() == 96);
    const char *owned = "/apps/system/permissions-probe/owned.txt";
    check("own-system-write-uses-w", query(owned, XFA_WRITE) == 0);
    long descriptor = call(SYS_OPEN, Word(owned), 1);
    const char byte = 'p';
    check("own-system-raw-write-after-downgrade", descriptor >= 0 && call(SYS_WRITE, descriptor, Word(&byte), 1) == 1);
    if (descriptor >= 0) call(SYS_CLOSE, descriptor);
    check("downgrade-revokes-external-nv", query("/ordinary-probe.txt", XFA_READ) == XPERM_NV);
#elif PROBE_KIND == 2
    check("ordinary-child-visitor-uid", call(102) == 65534);
    check("ordinary-child-own-data-readable", readable("/apps/permissions-probe/owned.txt"));
    check("ordinary-child-has-no-nv", query("/ordinary-probe.txt", XFA_READ) == XPERM_NV);
    check("ordinary-child-system-needs-sr", query("/apps/system/shell/shell.elf", XFA_READ) == XPERM_SR);
#elif PROBE_KIND == 3
    check("root-own-subtree-before-system", readable("/system/kernel.krl"));
    check("root-own-subtree-before-nv", readable("/ordinary-probe.txt"));
#else
    check("exec-source-own-data-readable", readable("/apps/permissions-probe/owned.txt"));
    call(SYS_EXECVE, Word("/apps/system/permissions-probe/probe.elf"));
    check("exec-system-image-must-not-return", false);
#endif
    call(SYS_EXIT_GROUP, failures ? 1 : 0);
#endif
    for (;;) asm volatile("pause");
}
