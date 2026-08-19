
extern "C" unsigned long long enter_syscall(unsigned long long syscall_number, unsigned long long arg1, unsigned long long arg2, unsigned long long arg3, unsigned long long arg4,
                                  unsigned long long arg5, unsigned long long arg6)
{
    unsigned long long      ret;
    register long r10 __asm__("r10") = arg4;
    register long r8 __asm__("r8")   = arg5;
    register long r9 __asm__("r9")   = arg6;
    __asm__ __volatile__("syscall"
                         : "=a"(ret)
                         : "a"(syscall_number), "D"(arg1), "S"(arg2), "d"(arg3), "r"(r10), "r"(r8), "r"(r9)
                         : "rcx", "r11", "memory");
    return ret;
}
extern "C" int execve(const char *filename, char *const argv[], char *const envp[])
{
    return (int)enter_syscall(59, (unsigned long long)filename, (unsigned long long)argv, (unsigned long long)envp, 0, 0, 0);
}
extern "C" int main(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    const char *sh_path   = "/bin/sh";
    char *const sh_argv[] = {(char *)"sh", (char *)"/usr/lib/xj380/graphical-session", (char *)"boot", 0};

    execve(sh_path, sh_argv, 0);
    return 1;
}
