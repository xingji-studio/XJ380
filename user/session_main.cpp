#include "./xapi/include/x3api.h"

static int run_native(const char *path, char **argv)
{
    INT64 pid = (INT64)xapi_RunArgs((char *)path, argv);
    if (pid < 0)
    {
        char buffer[192];
        snprintf(buffer, sizeof(buffer), "session-main: launch failed path=%s ret=%lld\n", path, (long long)pid);
        xapi_OutputSerial(buffer);
        return -1;
    }
    return (int)pid;
}

static bool session_ready()
{
    UserInfo user;
    memset(&user, 0, sizeof(user));
    xapi_GetCurrentUser(&user);
    return user.user_type != XUT_Root;
}

static int wait_login_ready(int login_pid)
{
    int status = 0;
    for (;;)
    {
        if (session_ready()) return 0;

        int ret = waitpid(login_pid, &status, WNOHANG);
        if (ret == login_pid)
        {
            if (session_ready()) return 0;
            return 1;
        }
        if (ret < 0)
        {
            return 1;
        }
        xapi_Sleep(30);
    }
}

static int supervise_session(int desktop_pid, int dock_pid)
{
    int status = 0;
    for (;;)
    {
        int ret = waitpid(desktop_pid, &status, WNOHANG);
        if (ret == desktop_pid)
        {
            return 1;
        }
        if (ret < 0)
        {
            return 1;
        }

        ret = waitpid(dock_pid, &status, WNOHANG);
        if (ret == dock_pid)
        {
            return 1;
        }
        if (ret < 0)
        {
            return 1;
        }

        xapi_Sleep(200);
    }
}

static int session_main_impl(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    char *login_argv[] = {(char *)"login.elf", NULL};
    int login_pid = run_native("/apps/system/login.elf", login_argv);
    if (login_pid < 0) return 1;

    if (wait_login_ready(login_pid) != 0)
    {
        return 1;
    }

    char *desktop_argv[] = {(char *)"desktop.elf", NULL};
    int desktop_pid = run_native("/apps/system/desktop.elf", desktop_argv);
    if (desktop_pid < 0) return 1;

    char *dock_argv[] = {(char *)"dock.elf", NULL};
    int dock_pid = run_native("/apps/system/dock.elf", dock_argv);
    if (dock_pid < 0) return 1;

    return supervise_session(desktop_pid, dock_pid);
}

extern "C" int session_main_cpp(int argc, char *argv[], char *envp[]) asm("_Z4mainiPPcS0_");
extern "C" int session_main_cpp(int argc, char *argv[], char *envp[])
{
    return session_main_impl(argc, argv, envp);
}
