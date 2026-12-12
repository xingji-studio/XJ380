// SPDX-License-Identifier: Apache-2.0
// Standalone Linux x86-64 guest regression for the timeout fallback interfaces.
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t alarms;

static void on_alarm(int sig)
{
    (void)sig;
    ++alarms;
}

static int check(int passed, const char *phase)
{
    printf("[xj380-signal-wait] phase=%s result=%s errno=%d\n", phase, passed ? "PASS" : "FAIL", passed ? 0 : errno);
    fflush(stdout);
    return passed ? 0 : 1;
}

static int suspend_for_alarm(sig_atomic_t previous)
{
    const uint64_t empty_mask = 0;
    while (alarms == previous)
    {
        errno = 0;
        if (syscall(SYS_rt_sigsuspend, &empty_mask, sizeof(empty_mask)) != -1 || errno != EINTR) return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc == 2 && strcmp(argv[1], "--exec-child") == 0)
    {
        // A pending alarm survives exec. The disposition was reset to default,
        // so the parent expects this process to terminate with SIGALRM.
        sigset_t empty;
        sigemptyset(&empty);
        if (sigprocmask(SIG_SETMASK, &empty, NULL) != 0) return 30;
        const uint64_t mask = 0;
        for (;;)
            if (syscall(SYS_rt_sigsuspend, &mask, sizeof(mask)) != -1 || errno != EINTR) return 31;
    }

    puts("[xj380-signal-wait] begin");
    uint64_t mask = 0;
    errno = 0;
    if (check(syscall(SYS_rt_sigsuspend, &mask, 0) == -1 && errno == EINVAL, "mask-size")) return 1;
    errno = 0;
    if (check(syscall(SYS_rt_sigsuspend, (void *)1, sizeof(mask)) == -1 && errno == EFAULT, "mask-address"))
        return 1;

    struct sigaction action = {0};
    action.sa_handler = on_alarm;
    sigemptyset(&action.sa_mask);
    if (check(sigaction(SIGALRM, &action, NULL) == 0, "handler")) return 1;
    sigset_t blocked, saved, observed;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGALRM);
    if (check(sigprocmask(SIG_BLOCK, &blocked, &saved) == 0, "block")) return 1;
    if (kill(getpid(), SIGALRM) != 0) return 1;
    if (check(alarms == 0 && suspend_for_alarm(0) == 0 && alarms == 1, "pending-before-wait")) return 1;
    if (check(sigprocmask(SIG_SETMASK, NULL, &observed) == 0 && sigismember(&observed, SIGALRM) == 1,
              "mask-restored")) return 1;

    if (check(syscall(SYS_alarm, 0) == 0 && syscall(SYS_alarm, 2) == 0, "alarm-arm")) return 1;
    long old = syscall(SYS_alarm, 1);
    if (check(old > 0 && old <= 2 && syscall(SYS_alarm, 0) == 1 && syscall(SYS_alarm, 0) == 0,
              "alarm-replace-cancel")) return 1;
    puts("[xj380-signal-wait] phase=alarm-wait begin");
    if (syscall(SYS_alarm, 1) != 0) return 1;
    if (check(suspend_for_alarm(1) == 0 && alarms == 2 && syscall(SYS_alarm, 0) == 0, "alarm-wakes-wait"))
        return 1;

    // Fork receives no timer. The parent cancels its own long timer after wait.
    if (syscall(SYS_alarm, 10) != 0) return 1;
    pid_t child = fork();
    if (child < 0) return 1;
    if (child == 0) _exit(syscall(SYS_alarm, 0) == 0 ? 0 : 20);
    int status = 0;
    if (check(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
              "fork-no-alarm")) return 1;
    if (check(syscall(SYS_alarm, 0) > 0, "parent-keeps-alarm")) return 1;

    // A separate child sets its timer, execs this same binary and waits for it.
    child = fork();
    if (child < 0) return 1;
    if (child == 0)
    {
        if (syscall(SYS_alarm, 1) != 0) _exit(21);
        execl("/proc/self/exe", argv[0], "--exec-child", (char *)NULL);
        _exit(22);
    }
    if (check(waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM,
              "exec-keeps-alarm")) return 1;
    if (check(sigprocmask(SIG_SETMASK, &saved, NULL) == 0, "final-mask")) return 1;
    puts("[xj380-signal-wait] PASS");
    return 0;
}
