// SPDX-License-Identifier: Apache-2.0
// Run an unmodified timeout under Linux with XJ380's timer_create ENOSYS.
#define _GNU_SOURCE
#include <errno.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--exit")) return 7;
    if (argc == 2 && (!strcmp(argv[1], "--wait") || !strcmp(argv[1], "--ignore-term")))
    {
        if (!strcmp(argv[1], "--ignore-term") && signal(SIGTERM, SIG_IGN) == SIG_ERR) return 125;
        puts("[timer-enosys] child-ready");
        fflush(stdout);
        for (;;) pause();
    }
    if (argc < 3 || strcmp(argv[1], "--deny")) return 125;
    // This affects only this disposable process and its descendants. Keep
    // the architecture check so another ABI cannot bypass the syscall match.
    struct sock_filter filter[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_timer_create, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog program = {sizeof(filter) / sizeof(filter[0]), filter};
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program))
    {
        perror("seccomp timer_create filter");
        return 125;
    }
    // Check the actual syscall boundary, not a replacement timer algorithm.
    errno = 0;
    if (syscall(SYS_timer_create, 0, NULL, NULL) != -1 || errno != ENOSYS) return 125;
    puts("[timer-enosys] timer_create=ENOSYS");
    fflush(stdout);
    execvp(argv[2], argv + 2);
    perror("exec timeout");
    return 125;
}
