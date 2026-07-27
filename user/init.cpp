#include "./xapi/include/x3api.h"

static int spawn_exec(char *path, char *const argv[])
{
    uint64_t pid = fork();
    if ((int64_t)pid < 0)
    {
        char logbuf[192];
        snprintf(logbuf, sizeof(logbuf), "init: fork failed path=%s ret=%lld\n", path, (long long)(int64_t)pid);
        xapi_OutputSerial(logbuf);
        return -1;
    }
    if (pid == 0)
    {
        execve(path, argv, NULL);
        {
            char logbuf[192];
            snprintf(logbuf, sizeof(logbuf), "init: execve failed path=%s errno=%d\n", path, errno);
            xapi_OutputSerial(logbuf);
        }
        exit(127);
    }
    return (int)pid;
}

static int init_main_impl(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    char *gslogd_argv[] = {
        (char *)"gslogd",
        (char *)"-s",
        (char *)"/run/gslog.sock",
        (char *)"-f",
        (char *)"/var/log/gslog.log",
        NULL,
    };
    if (spawn_exec((char *)"/apps/gslogd", gslogd_argv) < 0) return 1;

    sleep(1);

    char *gsmand_argv[] = {
        (char *)"gsmand",
        (char *)"-c",
        (char *)"/etc/gsman/services",
        (char *)"-s",
        (char *)"/run/gsman.sock",
        (char *)"-L",
        (char *)"/run/gslog.sock",
        NULL,
    };
    if (spawn_exec((char *)"/apps/gsmand", gsmand_argv) < 0) return 1;

    return 0;
}

extern "C" int init_main_cpp(int argc, char *argv[], char *envp[]) asm("_Z4mainiPPcS0_");
extern "C" int init_main_cpp(int argc, char *argv[], char *envp[])
{
    return init_main_impl(argc, argv, envp);
}
