#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <linux/futex.h>
#include <linux/openat2.h>
#include <linux/io_uring.h>
#include <linux/mount.h>
#include <linux/mman.h>
#include <linux/mempolicy.h>
#include <linux/perf_event.h>
#include <linux/bpf.h>
#include <linux/fs.h>
#include <linux/nsfs.h>
#include <linux/aio_abi.h>
#include <linux/sched.h>
#include <linux/sched/types.h>
#include <linux/capability.h>
#include <linux/landlock.h>
#include <linux/membarrier.h>
#include <linux/seccomp.h>
#include <linux/keyctl.h>
#include <linux/kcmp.h>
#include <linux/lsm.h>
#include <linux/quota.h>
#include <poll.h>
#include <signal.h>
#include <sched.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/fanotify.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <mqueue.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/signalfd.h>
#include <sys/un.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <sys/syscall.h>
#include <sys/times.h>
#include <sys/vfs.h>
#include <sys/utsname.h>
#include <sys/xattr.h>
#include <sys/wait.h>
#include <sys/uio.h>
#include <sys/sem.h>
#include <utime.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

struct item { char *name; long nr; };
struct list { struct item *v; size_t n, cap; };
struct linux_dirent64_probe { uint64_t ino; int64_t off; unsigned short reclen; unsigned char type; char name[]; };

static int add(struct list *l, const char *name, long nr) {
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 128;
        void *p = realloc(l->v, cap * sizeof(*l->v));
        if (!p) return -1;
        l->v = p; l->cap = cap;
    }
    l->v[l->n].name = strdup(name);
    if (!l->v[l->n].name) return -1;
    l->v[l->n++].nr = nr;
    return 0;
}

static void trim(char *s) {
    size_t n = strlen(s);
    while (n && (s[n-1] == '\n' || s[n-1] == '\r' || s[n-1] == ' ' || s[n-1] == '\t')) s[--n] = 0;
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    char *line = NULL; size_t cap = 0; ssize_t n = getline(&line, &cap, f);
    fclose(f);
    if (n < 0) { free(line); return NULL; }
    trim(line); return line;
}

static const char *arch_name(void) {
#if defined(__x86_64__)
    return "x86_64";
#elif defined(__i386__)
    return "i386";
#elif defined(__aarch64__)
    return "aarch64";
#elif defined(__arm__)
    return "arm";
#elif defined(__riscv)
    return "riscv";
#elif defined(__powerpc64__)
    return "ppc64";
#else
    return "unknown";
#endif
}

static int collect_syscalls(struct list *l) {
    const char *paths[] = {
        "/usr/include/asm/unistd.h", "/usr/include/x86_64-linux-gnu/asm/unistd.h",
        "/usr/include/aarch64-linux-gnu/asm/unistd.h", "/usr/include/arm-linux-gnueabihf/asm/unistd.h",
        "/usr/include/riscv64-linux-gnu/asm/unistd.h", "/usr/include/powerpc64le-linux-gnu/asm/unistd.h"
    };
    char selected[PATH_MAX] = "";
    for (size_t i=0; i<sizeof(paths)/sizeof(paths[0]); ++i) {
        if (access(paths[i], R_OK)==0) { snprintf(selected,sizeof(selected),"%s",paths[i]); break; }
    }
    if (!selected[0]) return -1;
    int pipefd[2];
    if (pipe(pipefd)<0) return -1;
    pid_t pid=fork();
    if (pid<0) { close(pipefd[0]); close(pipefd[1]); return -1; }
    if (pid==0) {
        dup2(pipefd[1],STDOUT_FILENO); close(pipefd[0]); close(pipefd[1]);
        execlp("cc","cc","-dM","-E","-include",selected,"-x","c","/dev/null",(char *)NULL);
        _exit(127);
    }
    close(pipefd[1]);
    FILE *fp=fdopen(pipefd[0],"r");
    if (!fp) { close(pipefd[0]); waitpid(pid,NULL,0); return -1; }
    char *line=NULL; size_t cap=0; ssize_t len;
    while ((len=getline(&line,&cap,fp))>=0) {
        (void)len;
        char name[256], value[128], extra;
        if (sscanf(line,"#define __NR_%255[A-Za-z0-9_] %127s %c",name,value,&extra)>=2) {
            char *end=NULL; errno=0; long nr=strtol(value,&end,0);
            if (!errno && end && *end==0 && add(l,name,nr)<0) { free(line); fclose(fp); waitpid(pid,NULL,0); return -1; }
        }
    }
    free(line); fclose(fp);
    int status=0; waitpid(pid,&status,0);
    return WIFEXITED(status) && WEXITSTATUS(status)==0 && l->n ? 0 : -1;
}

static int seen(const struct list *l, long nr, size_t before) {
    for (size_t i=0; i<before; ++i) if (l->v[i].nr == nr) return 1;
    return 0;
}

static void free_syscalls(struct list *calls) {
    for(size_t i=0;i<calls->n;++i) free(calls->v[i].name);
    free(calls->v);
}

// Export once on Linux, then use the same architecture/table in both guests.
// The supplied table is a trusted test artifact, just like the detector ELF.
static int load_syscalls(struct list *calls, const char *path) {
    FILE *file=fopen(path,"r");
    if(!file) return -1;
    char line[512],architecture[64],extra; unsigned bits=0;
    int valid=fgets(line,sizeof(line),file)!=NULL &&
        sscanf(line,"linux-abi-syscalls-v1 %63s %u %c",architecture,&bits,&extra)==2 &&
        !strcmp(architecture,arch_name()) && bits==sizeof(void*)*8;
    while(valid && fgets(line,sizeof(line),file)) {
        char name[128]; long number=-1;
        if(sscanf(line,"%ld %127s %c",&number,name,&extra)!=2 || number<0 || number>0x7fffffffL) {
            valid=0; break;
        }
        for(size_t i=0;name[i];++i) {
            char c=name[i];
            if(!((c>='a'&&c<='z') || (c>='A'&&c<='Z') || (c>='0'&&c<='9') || c=='_')) valid=0;
        }
        for(size_t i=0;i<calls->n;++i)
            if(calls->v[i].nr==number || !strcmp(calls->v[i].name,name)) valid=0;
        if(valid && add(calls,name,number)<0) valid=0;
    }
    if(ferror(file)) valid=0;
    fclose(file);
    return valid && calls->n ? 0 : -1;
}

static int export_syscalls(const struct list *calls, const char *path) {
    FILE *file=fopen(path,"w");
    if(!file) return -1;
    int error=fprintf(file,"linux-abi-syscalls-v1 %s %zu\n",arch_name(),sizeof(void*)*8)<0;
    for(size_t i=0;i<calls->n;++i)
        if(!seen(calls,calls->v[i].nr,i) && fprintf(file,"%ld %s\n",calls->v[i].nr,calls->v[i].name)<0) error=1;
    if(fclose(file)!=0) error=1;
    return error ? -1 : 0;
}

static void filter_filesystem_syscalls(struct list *calls) {
    static const char *names[]={
        "open","openat","openat2","creat","close","close_range","read","write","readv","writev",
        "pread64","pwrite64","preadv","pwritev","preadv2","pwritev2","lseek","fcntl","flock",
        "dup","dup2","dup3","stat","lstat","fstat","newfstatat","statx","statfs","fstatfs",
        "getdents","getdents64","getcwd","chdir","fchdir","mkdir","mkdirat","rmdir","unlink","unlinkat",
        "rename","renameat","renameat2","link","linkat","symlink","symlinkat","readlink","readlinkat",
        "access","faccessat","faccessat2","chmod","fchmod","fchmodat","fchmodat2","chown","lchown",
        "fchown","fchownat","utime","utimes","futimesat","utimensat","mknod","mknodat","truncate",
        "ftruncate","fallocate","fadvise64","readahead","fsync","fdatasync","sync_file_range","syncfs",
        "copy_file_range","sendfile","setxattr","lsetxattr","fsetxattr","getxattr","lgetxattr","fgetxattr",
        "listxattr","llistxattr","flistxattr","removexattr","lremovexattr","fremovexattr"
    };
    size_t kept=0;
    for(size_t i=0;i<calls->n;++i) {
        int keep=0;
        for(size_t j=0;j<sizeof(names)/sizeof(names[0]);++j) if(!strcmp(calls->v[i].name,names[j])) keep=1;
        if(keep) calls->v[kept++]=calls->v[i]; else free(calls->v[i].name);
    }
    calls->n=kept;
}

static char temp_probe_path[PATH_MAX];
static char probe_detail[160];

struct probe_result { int status; int error; long value; char detail[160]; };

#include "tests/linux_abi_fs_contracts.h"

static void probe_signal_handler(int signo) { (void)signo; }

static long test_interruptible_syscall(const char *name,long nr) {
    struct sigaction sa,old; memset(&sa,0,sizeof(sa)); sa.sa_handler=probe_signal_handler; sigemptyset(&sa.sa_mask);
    if(sigaction(SIGUSR1,&sa,&old)!=0) return -1;
    pid_t sender=fork(); if(sender<0) { sigaction(SIGUSR1,&old,NULL); return -1; }
    if(sender==0) { usleep(10000); syscall(SYS_kill,getppid(),SIGUSR1); syscall(SYS_exit,0); }
    errno=0; long r;
    if(!strcmp(name,"pause")) r=syscall(nr);
    else { sigset_t mask; sigfillset(&mask); sigdelset(&mask,SIGUSR1); r=syscall(nr,&mask,sizeof(uint64_t)); }
    int e=errno,st=0; waitpid(sender,&st,0); sigaction(SIGUSR1,&old,NULL);
    return r==-1&&e==EINTR&&WIFEXITED(st)&&WEXITSTATUS(st)==0?0:-1;
}

static int create_probe_file(const char *path) {
    int fd=(int)syscall(SYS_openat,AT_FDCWD,path,O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC,0600);
    if(fd<0) return -1;
    return (int)syscall(SYS_close,fd);
}

static long path_probe_result(const char *name, long result, int error, int correct) {
    if (result == 0 && correct) { errno = 0; return 0; }
    errno = result < 0 ? error : EIO;
    snprintf(probe_detail, sizeof(probe_detail), "%s.%s: rc=%ld errno=%d", name,
             result < 0 ? "call" : "verify", result, errno);
    return -1;
}

static long test_path_syscall(const char *name, long nr) {
    char a[PATH_MAX],b[PATH_MAX],target[PATH_MAX];
    struct stat before,after;
    snprintf(a,sizeof(a),"/tmp/linux-abi-a-%ld",(long)getpid());
    snprintf(b,sizeof(b),"/tmp/linux-abi-b-%ld",(long)getpid());
    snprintf(target,sizeof(target),"/tmp/linux-abi-link-%ld",(long)getpid());
    unlink(a); unlink(b); unlink(target); rmdir(a);
    if(!strcmp(name,"mkdir") || !strcmp(name,"mkdirat") || !strcmp(name,"rmdir")) {
        long made=syscall(SYS_mkdirat,AT_FDCWD,a,0700); if(made<0) return -1;
        long result=!strcmp(name,"rmdir")?syscall(nr,a):!strcmp(name,"mkdirat")?syscall(nr,AT_FDCWD,b,0700):syscall(nr,b,0700);
        int error=errno, correct=result==0;
        if(result==0 && !strcmp(name,"rmdir")) {
            correct=access(a,F_OK)<0&&errno==ENOENT;
        } else if(result==0) {
            const char *dir=!strcmp(name,"rmdir")?a:b;
            correct=stat(dir,&after)==0&&S_ISDIR(after.st_mode);
            syscall(SYS_unlinkat,AT_FDCWD,dir,AT_REMOVEDIR);
        }
        syscall(SYS_unlinkat,AT_FDCWD,a,AT_REMOVEDIR); syscall(SYS_unlinkat,AT_FDCWD,b,AT_REMOVEDIR);
        return path_probe_result(name,result,error,correct);
    }
    if(!strcmp(name,"unlink") || !strcmp(name,"unlinkat")) {
        if(create_probe_file(a)<0) return -1;
        long result=!strcmp(name,"unlink")?syscall(nr,a):syscall(nr,AT_FDCWD,a,0);
        int error=errno, missing=access(a,F_OK)<0&&errno==ENOENT; unlink(a);
        return path_probe_result(name,result,error,missing);
    }
    if(!strcmp(name,"rename") || !strcmp(name,"renameat") || !strcmp(name,"renameat2")) {
        if(create_probe_file(a)<0) return -1;
        long result=!strcmp(name,"rename")?syscall(nr,a,b):!strcmp(name,"renameat")?syscall(nr,AT_FDCWD,a,AT_FDCWD,b):syscall(nr,AT_FDCWD,a,AT_FDCWD,b,0);
        int error=errno, ok=result==0&&access(b,F_OK)==0; unlink(a); unlink(b);
        return path_probe_result(name,result,error,ok);
    }
    if(!strcmp(name,"link") || !strcmp(name,"linkat")) {
        if(stat(temp_probe_path,&before)!=0) return -1;
        long result=!strcmp(name,"link")?syscall(nr,temp_probe_path,b):syscall(nr,AT_FDCWD,temp_probe_path,AT_FDCWD,b,0);
        int error=errno, ok=result==0&&stat(b,&after)==0&&before.st_ino==after.st_ino;
        unlink(b); return path_probe_result(name,result,error,ok);
    }
    if(!strcmp(name,"symlink") || !strcmp(name,"symlinkat")) {
        long result=!strcmp(name,"symlink")?syscall(nr,"/tmp",target):syscall(nr,"/tmp",AT_FDCWD,target);
        int error=errno;
        char value[PATH_MAX]; long n=result==0?syscall(SYS_readlinkat,AT_FDCWD,target,value,sizeof(value)):-1;
        int ok=n==4&&!memcmp(value,"/tmp",4); unlink(target);
        return path_probe_result(name,result,error,ok);
    }
    if(!strcmp(name,"chmod") || !strcmp(name,"fchmodat") || !strcmp(name,"fchmodat2")) {
        long result=!strcmp(name,"chmod")?syscall(nr,temp_probe_path,0600):!strcmp(name,"fchmodat")?syscall(nr,AT_FDCWD,temp_probe_path,0600):syscall(nr,AT_FDCWD,temp_probe_path,0600,0);
        if(result!=0||stat(temp_probe_path,&after)!=0||(after.st_mode&0777)!=0600) return -1;
        return 0;
    }
    if(!strcmp(name,"chown")||!strcmp(name,"lchown")||!strcmp(name,"fchown")||!strcmp(name,"fchownat")) {
        uid_t uid=getuid(); gid_t gid=getgid(); long result;
        if(!strcmp(name,"chown")||!strcmp(name,"lchown")) result=syscall(nr,temp_probe_path,uid,gid);
        else if(!strcmp(name,"fchown")) { int fd=(int)syscall(SYS_openat,AT_FDCWD,temp_probe_path,O_RDONLY,0); if(fd<0) return -1; result=syscall(nr,fd,uid,gid); syscall(SYS_close,fd); }
        else result=syscall(nr,AT_FDCWD,temp_probe_path,uid,gid,0);
        if(result!=0||stat(temp_probe_path,&after)!=0||after.st_uid!=uid||after.st_gid!=gid) return -1;
        return 0;
    }
    if(!strcmp(name,"utime")||!strcmp(name,"utimes")||!strcmp(name,"futimesat")||!strcmp(name,"utimensat")) {
        long result;
        if(!strcmp(name,"utime")) { struct utimbuf t={.actime=1700000000,.modtime=1700000000}; result=syscall(nr,temp_probe_path,&t); }
        else if(!strcmp(name,"utimes")||!strcmp(name,"futimesat")) { struct timeval t[2]={{1700000000,0},{1700000000,0}}; result=!strcmp(name,"utimes")?syscall(nr,temp_probe_path,t):syscall(nr,AT_FDCWD,temp_probe_path,t); }
        else { struct timespec t[2]={{1700000000,0},{1700000000,0}}; result=syscall(nr,AT_FDCWD,temp_probe_path,t,0); }
        return result;
    }
    if(!strcmp(name,"mknod")||!strcmp(name,"mknodat")) {
        long result=!strcmp(name,"mknod")?syscall(nr,a,S_IFIFO|0600,0):syscall(nr,AT_FDCWD,a,S_IFIFO|0600,0);
        int error=errno, ok=result==0&&lstat(a,&after)==0&&S_ISFIFO(after.st_mode);
        unlink(a); return path_probe_result(name,result,error,ok);
    }
    if(!strcmp(name,"truncate")) { long r=syscall(nr,temp_probe_path,0); return r==0&&stat(temp_probe_path,&after)==0&&after.st_size==0?0:-1; }
    if(!strcmp(name,"chdir")) { long r=syscall(nr,"/tmp"); char cwd[PATH_MAX]; return r==0&&syscall(SYS_getcwd,cwd,sizeof(cwd))>0&&!strcmp(cwd,"/tmp")?0:-1; }
    if(!strcmp(name,"fchdir")) { int fd=(int)syscall(SYS_openat,AT_FDCWD,"/tmp",O_RDONLY|O_DIRECTORY,0); if(fd<0) return -1; long r=syscall(nr,fd); syscall(SYS_close,fd); char cwd[PATH_MAX]; return r==0&&syscall(SYS_getcwd,cwd,sizeof(cwd))>0&&!strcmp(cwd,"/tmp")?0:-1; }
    if(!strcmp(name,"fchroot")) { int fd=(int)syscall(SYS_openat,AT_FDCWD,"/tmp",O_RDONLY|O_DIRECTORY,0); if(fd<0) return -1; long r=syscall(nr,fd); syscall(SYS_close,fd); if(r!=0||chdir("/")!=0) return -1; struct stat st; return stat("/",&st)==0&&S_ISDIR(st.st_mode)?0:-1; }
    errno=ENOTSUP; return -1;
}

static long test_socket_syscall(const char *name, long nr) {
    if(!strcmp(name,"bind") || !strcmp(name,"listen") || !strcmp(name,"connect") || !strcmp(name,"accept") || !strcmp(name,"accept4")) {
        char path[sizeof(((struct sockaddr_un *)0)->sun_path)]; snprintf(path,sizeof(path),"/tmp/abi-sock-%ld",(long)getpid()); unlink(path);
        int server=(int)syscall(SYS_socket,AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0); if(server<0) return -1;
        struct sockaddr_un addr; memset(&addr,0,sizeof(addr)); addr.sun_family=AF_UNIX; snprintf(addr.sun_path,sizeof(addr.sun_path),"%s",path);
        long bound=!strcmp(name,"bind")?syscall(nr,server,&addr,sizeof(addr)):syscall(SYS_bind,server,&addr,sizeof(addr)); if(bound!=0) { syscall(SYS_close,server); return -1; }
        long result=0;
        if(!strcmp(name,"bind")) { struct sockaddr_un got; socklen_t len=sizeof(got); result=syscall(SYS_getsockname,server,&got,&len); if(result==0&&strcmp(got.sun_path,path)) result=-1; }
        else {
            long listened=!strcmp(name,"listen")?syscall(nr,server,1):syscall(SYS_listen,server,1); if(listened!=0) result=-1;
            else if(!strcmp(name,"listen")) result=0;
            else {
                int client=(int)syscall(SYS_socket,AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);
                long connected=client<0?-1:!strcmp(name,"connect")?syscall(nr,client,&addr,sizeof(addr)):syscall(SYS_connect,client,&addr,sizeof(addr));
                if(client<0 || connected!=0) result=-1;
                else if(!strcmp(name,"connect")) result=0;
                else { result=!strcmp(name,"accept")?syscall(nr,server,NULL,NULL):syscall(nr,server,NULL,NULL,SOCK_CLOEXEC); if(result>=0) syscall(SYS_close,(int)result); }
                if(client>=0) syscall(SYS_close,client);
            }
        }
        syscall(SYS_close,server); unlink(path); return result<0?-1:0;
    }
    int p[2]; long r=syscall(SYS_socketpair,AF_UNIX,SOCK_DGRAM,0,p); if(r!=0) return -1;
    char sent='q',received=0;
    if(!strcmp(name,"getsockname")||!strcmp(name,"getpeername")) { struct sockaddr_un addr; socklen_t len=sizeof(addr); r=syscall(nr,p[0],&addr,&len); if(r==0&&addr.sun_family!=AF_UNIX) r=-1; }
    else if(!strcmp(name,"sendmmsg")) { struct iovec iov={.iov_base=&sent,.iov_len=1}; struct mmsghdr msg; memset(&msg,0,sizeof(msg)); msg.msg_hdr.msg_iov=&iov; msg.msg_hdr.msg_iovlen=1; r=syscall(nr,p[0],&msg,1,0); if(r==1&&msg.msg_len!=1) r=-1; }
    else if(!strcmp(name,"recvmmsg")) { if(syscall(SYS_write,p[0],&sent,1)!=1) r=-1; else { struct iovec iov={.iov_base=&received,.iov_len=1}; struct mmsghdr msg; memset(&msg,0,sizeof(msg)); msg.msg_hdr.msg_iov=&iov; msg.msg_hdr.msg_iovlen=1; struct timespec zero={0,0}; r=syscall(nr,p[1],&msg,1,MSG_DONTWAIT,&zero); if(r==1&&(msg.msg_len!=1||received!=sent)) r=-1; } }
    else if(!strcmp(name,"setsockopt")) { int v=1; r=syscall(nr,p[0],SOL_SOCKET,SO_PASSCRED,&v,sizeof(v)); if(r==0) { socklen_t n=sizeof(v); r=syscall(SYS_getsockopt,p[0],SOL_SOCKET,SO_PASSCRED,&v,&n); if(r==0&&v!=1) r=-1; } }
    else if(!strcmp(name,"getsockopt")) { int type=0; socklen_t n=sizeof(type); r=syscall(nr,p[0],SOL_SOCKET,SO_TYPE,&type,&n); if(r==0&&type!=SOCK_DGRAM) r=-1; }
    else if(!strcmp(name,"sendto")) r=syscall(nr,p[0],&sent,1,0,NULL,0);
    else if(!strcmp(name,"recvfrom")) { if(syscall(SYS_write,p[1],&sent,1)!=1) r=-1; else r=syscall(nr,p[0],&received,1,0,NULL,NULL); if(r==1&&received!=sent) r=-1; }
    else if(!strcmp(name,"sendmsg") || !strcmp(name,"recvmsg")) {
        struct iovec iov={.iov_base=!strcmp(name,"sendmsg")?(void *)&sent:(void *)&received,.iov_len=1}; struct msghdr msg; memset(&msg,0,sizeof(msg)); msg.msg_iov=&iov; msg.msg_iovlen=1;
        if(!strcmp(name,"sendmsg")) r=syscall(nr,p[0],&msg,0);
        else { if(syscall(SYS_write,p[1],&sent,1)!=1) r=-1; else r=syscall(nr,p[0],&msg,0); if(r==1&&received!=sent) r=-1; }
    } else if(!strcmp(name,"shutdown")) { r=syscall(nr,p[0],SHUT_WR); }
    else r=-1;
    syscall(SYS_close,p[0]); syscall(SYS_close,p[1]); return r<0?-1:0;
}

static long test_vector_file_syscall(const char *name,long nr) {
    int fd=(int)syscall(SYS_openat,AT_FDCWD,temp_probe_path,O_RDWR|O_TRUNC|O_CLOEXEC,0); if(fd<0) return -1;
    char sent[]="vector-abi",received[sizeof(sent)]; memset(received,0,sizeof(received));
    struct iovec iov={.iov_base=sent,.iov_len=sizeof(sent)};
    long r=-1;
    if(!strcmp(name,"writev")) r=syscall(nr,fd,&iov,1);
    else if(!strcmp(name,"pwritev")) r=syscall(nr,fd,&iov,1,0);
    else if(!strcmp(name,"pwritev2")) r=syscall(nr,fd,&iov,1,0,0,0);
    else {
        if(syscall(SYS_write,fd,sent,sizeof(sent))!=(long)sizeof(sent)) goto done;
        if(!strcmp(name,"readv")&&syscall(SYS_lseek,fd,0,SEEK_SET)!=0) goto done;
        struct iovec out={.iov_base=received,.iov_len=sizeof(received)};
        if(!strcmp(name,"readv")) r=syscall(nr,fd,&out,1);
        else if(!strcmp(name,"preadv")) r=syscall(nr,fd,&out,1,0);
        else if(!strcmp(name,"preadv2")) r=syscall(nr,fd,&out,1,0,0,0);
        else if(!strcmp(name,"pread64")) r=syscall(nr,fd,received,sizeof(received),0);
        else if(!strcmp(name,"pwrite64")) r=syscall(nr,fd,sent,sizeof(sent),0);
        if(r==(long)sizeof(sent)&&(!strcmp(name,"readv")||!strncmp(name,"pread",5))&&memcmp(received,sent,sizeof(sent))) r=-1;
    }
    if(r==(long)sizeof(sent) && (!strncmp(name,"writev",6)||!strncmp(name,"pwritev",7)||!strcmp(name,"pwrite64"))) {
        memset(received,0,sizeof(received)); if(syscall(SYS_pread64,fd,received,sizeof(received),0)!=(long)sizeof(sent)||memcmp(received,sent,sizeof(sent))) r=-1;
    }
done:
    syscall(SYS_close,fd); return r==(long)sizeof(sent)?0:-1;
}

static long test_sysv_ipc(const char *name,long nr) {
    if(!strcmp(name,"semget")||!strcmp(name,"semop")||!strcmp(name,"semtimedop")||!strcmp(name,"semctl")) {
        int id=(int)syscall(SYS_semget,IPC_PRIVATE,1,IPC_CREAT|0600); if(id<0) return -1;
        long result=0;
        if(!strcmp(name,"semget")) { result=syscall(nr,IPC_PRIVATE,1,IPC_CREAT|0600); if(result>=0) syscall(SYS_semctl,(int)result,0,IPC_RMID,0); }
        else if(!strcmp(name,"semctl")) result=syscall(nr,id,0,IPC_RMID,0);
        else {
            struct sembuf op={.sem_num=0,.sem_op=1,.sem_flg=IPC_NOWAIT};
            if(!strcmp(name,"semtimedop")) { struct timespec zero={0,0}; result=syscall(nr,id,&op,1,&zero); }
            else result=syscall(nr,id,&op,1);
            if(result==0 && syscall(SYS_semctl,id,0,GETVAL,0)!=1) result=-1;
        }
        if(strcmp(name,"semctl")) syscall(SYS_semctl,id,0,IPC_RMID,0);
        return result<0?-1:0;
    }
    if(!strcmp(name,"msgget")||!strcmp(name,"msgsnd")||!strcmp(name,"msgrcv")||!strcmp(name,"msgctl")) {
        int id=(int)syscall(SYS_msgget,IPC_PRIVATE,IPC_CREAT|0600); if(id<0) return -1;
        struct { long type; char text[16]; } msg={.type=7,.text="abi-message"};
        long result=0;
        if(!strcmp(name,"msgget")) { result=syscall(nr,IPC_PRIVATE,IPC_CREAT|0600); if(result>=0) syscall(SYS_msgctl,(int)result,IPC_RMID,NULL); }
        else if(!strcmp(name,"msgsnd")) result=syscall(nr,id,&msg,sizeof(msg.text),IPC_NOWAIT);
        else if(!strcmp(name,"msgrcv")) {
            if(syscall(SYS_msgsnd,id,&msg,sizeof(msg.text),IPC_NOWAIT)<0) result=-1;
            else { memset(&msg,0,sizeof(msg)); result=syscall(nr,id,&msg,sizeof(msg.text),7,IPC_NOWAIT); if(result==(long)sizeof(msg.text)&&strcmp(msg.text,"abi-message")) result=-1; }
        } else { struct msqid_ds ds; result=syscall(nr,id,IPC_STAT,&ds); if(result==0&&ds.msg_qnum!=0) result=-1; }
        syscall(SYS_msgctl,id,IPC_RMID,NULL);
        return result<0?-1:0;
    }
    if(!strcmp(name,"shmget")||!strcmp(name,"shmat")||!strcmp(name,"shmdt")||!strcmp(name,"shmctl")) {
        int id=(int)syscall(SYS_shmget,IPC_PRIVATE,4096,IPC_CREAT|0600); if(id<0) return -1;
        long result=0;
        if(!strcmp(name,"shmget")) { result=syscall(nr,IPC_PRIVATE,4096,IPC_CREAT|0600); if(result>=0) syscall(SYS_shmctl,(int)result,IPC_RMID,NULL); }
        else if(!strcmp(name,"shmctl")) { struct shmid_ds ds; result=syscall(nr,id,IPC_STAT,&ds); if(result==0&&ds.shm_segsz<4096) result=-1; }
        else {
            void *p=(void *)syscall(SYS_shmat,id,NULL,0); if(p==(void *)-1) result=-1;
            else if(!strcmp(name,"shmat")) { memcpy(p,"abi-shm",8); if(memcmp(p,"abi-shm",8)) result=-1; syscall(SYS_shmdt,p); }
            else result=syscall(nr,p);
        }
        syscall(SYS_shmctl,id,IPC_RMID,NULL);
        return result<0?-1:0;
    }
    errno=ENOTSUP; return -1;
}

static long test_mqueue_syscall(const char *name,long nr) {
    char qname[64]; snprintf(qname,sizeof(qname),"/linuxabi-%ld",(long)getpid()); (void)syscall(SYS_mq_unlink,qname);
    char qname2[72]; snprintf(qname2,sizeof(qname2),"%s-open",qname);
    struct mq_attr attr; memset(&attr,0,sizeof(attr)); attr.mq_maxmsg=4; attr.mq_msgsize=32;
    int fd=(int)syscall(SYS_mq_open,qname,O_CREAT|O_EXCL|O_RDWR|O_NONBLOCK|O_CLOEXEC,0600,&attr); if(fd<0) return -1;
    long result=0;
    if(!strcmp(name,"mq_open")) { result=syscall(nr,qname2,O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC,0600,&attr); if(result>=0) { syscall(SYS_mq_unlink,qname2); syscall(SYS_close,(int)result); } }
    else if(!strcmp(name,"mq_unlink")) { result=syscall(nr,qname); if(result==0) { errno=0; long check=syscall(SYS_mq_open,qname,O_RDONLY|O_CLOEXEC); if(check>=0) { syscall(SYS_close,(int)check); result=-1; } else if(errno!=ENOENT) result=-1; } }
    else if(!strcmp(name,"mq_getsetattr")) { struct mq_attr old; result=syscall(nr,fd,NULL,&old); if(result==0&&(old.mq_maxmsg!=4||old.mq_msgsize!=32)) result=-1; }
    else if(!strcmp(name,"mq_timedsend")) { const char msg[]="mq-probe"; struct timespec end; clock_gettime(CLOCK_REALTIME,&end); end.tv_sec++; result=syscall(nr,fd,msg,sizeof(msg),0,&end); }
    else if(!strcmp(name,"mq_timedreceive")) { const char msg[]="mq-probe"; struct timespec end; clock_gettime(CLOCK_REALTIME,&end); end.tv_sec++; if(syscall(SYS_mq_timedsend,fd,msg,sizeof(msg),0,&end)<0) result=-1; else { char got[32]; unsigned prio=0; result=syscall(nr,fd,got,sizeof(got),&prio,&end); if(result==(long)sizeof(msg)&&memcmp(got,msg,sizeof(msg))) result=-1; } }
    else if(!strcmp(name,"mq_notify")) { struct sigevent sev; memset(&sev,0,sizeof(sev)); sev.sigev_notify=SIGEV_NONE; result=syscall(nr,fd,&sev); if(result==0) syscall(SYS_mq_notify,fd,NULL); }
    syscall(SYS_close,fd); (void)syscall(SYS_mq_unlink,qname);
    return result<0?-1:0;
}

static long test_timer_syscall(const char *name,long nr) {
    struct sigevent sev; memset(&sev,0,sizeof(sev)); sev.sigev_notify=SIGEV_NONE;
    int id=-1; long created=syscall(SYS_timer_create,CLOCK_MONOTONIC,&sev,&id); if(created!=0) return -1;
    long result=0;
    if(!strcmp(name,"timer_create")) result=created;
    else if(!strcmp(name,"timer_delete")) { result=syscall(nr,id); id=-1; }
    else if(!strcmp(name,"timer_getoverrun")) { result=syscall(nr,id); if(result<0) result=-1; }
    else if(!strcmp(name,"timer_gettime")) { struct itimerspec it; result=syscall(nr,id,&it); if(result==0&&(it.it_value.tv_nsec<0||it.it_value.tv_nsec>=1000000000L)) result=-1; }
    else if(!strcmp(name,"timer_settime")) { struct itimerspec it; memset(&it,0,sizeof(it)); result=syscall(nr,id,0,&it,NULL); }
    if(id>=0) syscall(SYS_timer_delete,id);
    return result<0?-1:0;
}

static long test_iouring_syscall(const char *name,long nr) {
    struct io_uring_params params; memset(&params,0,sizeof(params));
    int fd=(int)syscall(SYS_io_uring_setup,2,&params); if(fd<0) return -1;
    long result;
    if(!strcmp(name,"io_uring_enter")) result=syscall(nr,fd,0,0,0,NULL,0);
    else { size_t bytes=sizeof(struct io_uring_probe)+256*sizeof(struct io_uring_probe_op); struct io_uring_probe *probe=calloc(1,bytes); if(!probe) { syscall(SYS_close,fd); return -1; } result=syscall(nr,fd,IORING_REGISTER_PROBE,probe,256); free(probe); }
    int e=errno; syscall(SYS_close,fd); errno=e; return result==0?0:-1;
}

static long test_xattr_syscall(const char *name,long nr) {
    static const char key[]="user.linuxabi";
    static const char value[]="xattr-check";
    int fd=(int)syscall(SYS_openat,AT_FDCWD,temp_probe_path,O_RDWR|O_CLOEXEC,0); if(fd<0) return -1;
    (void)syscall(SYS_fremovexattr,fd,key);
    long result=0;
    if(!strcmp(name,"setxattr")||!strcmp(name,"lsetxattr")||!strcmp(name,"fsetxattr")) {
        result=!strcmp(name,"fsetxattr")?syscall(nr,fd,key,value,sizeof(value),0):syscall(nr,temp_probe_path,key,value,sizeof(value),0);
        char got[sizeof(value)]; long n=syscall(SYS_fgetxattr,fd,key,got,sizeof(got));
        if(result==0&&(n!=(long)sizeof(value)||memcmp(got,value,sizeof(value)))) result=-1;
    } else if(!strcmp(name,"getxattr")||!strcmp(name,"lgetxattr")||!strcmp(name,"fgetxattr")) {
        if(syscall(SYS_fsetxattr,fd,key,value,sizeof(value),0)!=0) result=-1;
        else { char got[sizeof(value)]; result=!strcmp(name,"fgetxattr")?syscall(nr,fd,key,got,sizeof(got)):syscall(nr,temp_probe_path,key,got,sizeof(got)); if(result==(long)sizeof(value)&&memcmp(got,value,sizeof(value))) result=-1; else if(result!=(long)sizeof(value)) result=-1; }
    } else if(!strcmp(name,"listxattr")||!strcmp(name,"llistxattr")||!strcmp(name,"flistxattr")) {
        if(syscall(SYS_fsetxattr,fd,key,value,sizeof(value),0)!=0) result=-1;
        else { char names[256]={0}; result=!strcmp(name,"flistxattr")?syscall(nr,fd,names,sizeof(names)):syscall(nr,temp_probe_path,names,sizeof(names)); if(result>0&&!memmem(names,(size_t)result,key,sizeof(key))) result=-1; }
    } else {
        if(syscall(SYS_fsetxattr,fd,key,value,sizeof(value),0)!=0) result=-1;
        else { result=!strcmp(name,"fremovexattr")?syscall(nr,fd,key):!strcmp(name,"lremovexattr")?syscall(nr,temp_probe_path,key):syscall(nr,temp_probe_path,key); if(result==0&&syscall(SYS_fgetxattr,fd,key,NULL,0)>=0) result=-1; }
    }
    (void)syscall(SYS_fremovexattr,fd,key); syscall(SYS_close,fd); return result<0?-1:0;
}

static long test_removexattrat_syscall(long nr) {
    static const char key[]="user.linuxabiat",value[]="xattrat-check";
    (void)syscall(SYS_removexattr,temp_probe_path,key);
    if(syscall(SYS_setxattr,temp_probe_path,key,value,sizeof(value),0)!=0) return -1;
    long result=syscall(nr,AT_FDCWD,temp_probe_path,0,key);
    int absent=errno=0,check=(int)syscall(SYS_getxattr,temp_probe_path,key,NULL,0); absent=check<0&&errno==ENODATA;
    (void)syscall(SYS_removexattr,temp_probe_path,key);
    return result==0&&absent?0:-1;
}

static long test_advanced_file_syscall(const char *name,long nr) {
    int fd=(int)syscall(SYS_openat,AT_FDCWD,temp_probe_path,O_RDWR|O_CLOEXEC,0); if(fd<0) return -1;
    long result=-1;
    if(!strcmp(name,"fallocate")) { result=syscall(nr,fd,0,0,4096); if(result==0) { struct stat st; if(syscall(SYS_fstat,fd,&st)!=0||st.st_size<4096) result=-1; } }
    else if(!strcmp(name,"fadvise64")) { errno=0; result=syscall(nr,fd,0,4096,POSIX_FADV_NORMAL); }
    else if(!strcmp(name,"readahead")) { result=syscall(nr,fd,0,4096); }
    else if(!strcmp(name,"sync_file_range")) { result=syscall(nr,fd,0,4096,SYNC_FILE_RANGE_WAIT_BEFORE|SYNC_FILE_RANGE_WRITE|SYNC_FILE_RANGE_WAIT_AFTER); }
    else if(!strcmp(name,"copy_file_range")) {
        char dstpath[PATH_MAX]; snprintf(dstpath,sizeof(dstpath),"/tmp/linux-abi-copy-%ld",(long)getpid());
        int dst=(int)syscall(SYS_openat,AT_FDCWD,dstpath,O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC,0600);
        if(dst>=0) { syscall(SYS_ftruncate,fd,0); syscall(SYS_lseek,fd,0,SEEK_SET); const char text[]="copy-check"; syscall(SYS_write,fd,text,sizeof(text)); syscall(SYS_lseek,fd,0,SEEK_SET); off_t in=0,out=0; result=syscall(nr,fd,&in,dst,&out,sizeof(text),0); if(result==(long)sizeof(text)) { char got[sizeof(text)]; if(syscall(SYS_pread64,dst,got,sizeof(got),0)!=(long)sizeof(got)||memcmp(got,text,sizeof(text))) result=-1; } syscall(SYS_close,dst); unlink(dstpath); }
    }
    syscall(SYS_close,fd);
    int zero_success=!strcmp(name,"fallocate")||!strcmp(name,"fadvise64")||!strcmp(name,"readahead")||!strcmp(name,"sync_file_range");
    return (zero_success&&result==0)||result>0?0:-1;
}

static long test_pipe_transfer_syscall(const char *name,long nr) {
    int in[2],out[2]; if(syscall(SYS_pipe2,in,O_CLOEXEC)!=0||syscall(SYS_pipe2,out,O_CLOEXEC)!=0) return -1;
    char sent='z',got=0; long r=-1;
    if(!strcmp(name,"vmsplice")) { struct iovec iov={.iov_base=&sent,.iov_len=1}; r=syscall(nr,out[1],&iov,1,0); }
    else {
        if(syscall(SYS_write,in[1],&sent,1)!=1) goto done;
        if(!strcmp(name,"splice")) r=syscall(nr,in[0],NULL,out[1],NULL,1,0);
        else r=syscall(nr,in[0],out[1],1,0);
    }
    if(r==1 && (syscall(SYS_read,out[0],&got,1)!=1||got!=sent)) r=-1;
done:
    syscall(SYS_close,in[0]); syscall(SYS_close,in[1]); syscall(SYS_close,out[0]); syscall(SYS_close,out[1]);
    return r==1?0:-1;
}

static long test_aio_syscall(const char *name,long nr) {
    aio_context_t ctx=0; long result=-1;
    if(!strcmp(name,"io_setup")) { result=syscall(nr,2,&ctx); if(result==0) syscall(SYS_io_destroy,ctx); return result; }
    if(syscall(SYS_io_setup,2,&ctx)!=0) return -1;
    if(!strcmp(name,"io_destroy")) { result=syscall(nr,ctx); ctx=0; }
    else if(!strcmp(name,"io_getevents")||!strcmp(name,"io_pgetevents")) { struct io_event events[1]; struct timespec zero={0,0}; result=!strcmp(name,"io_getevents")?syscall(nr,ctx,0,1,events,&zero):syscall(nr,ctx,0,1,events,&zero,NULL,sizeof(uint64_t)); }
    else if(!strcmp(name,"io_submit")) {
        int fd=(int)syscall(SYS_openat,AT_FDCWD,temp_probe_path,O_RDWR|O_CLOEXEC,0);
        char expected[]="aio-check",actual[sizeof(expected)]; memset(actual,0,sizeof(actual));
        if(fd>=0&&syscall(SYS_pwrite64,fd,expected,sizeof(expected),0)==(long)sizeof(expected)) {
            struct iocb cb; memset(&cb,0,sizeof(cb)); cb.aio_lio_opcode=IOCB_CMD_PREAD; cb.aio_fildes=(uint32_t)fd; cb.aio_buf=(uint64_t)(uintptr_t)actual; cb.aio_nbytes=sizeof(actual); cb.aio_offset=0;
            struct iocb *cbs[]={&cb}; result=syscall(nr,ctx,1,cbs);
            if(result==1) { struct io_event ev; struct timespec timeout={1,0}; long n=syscall(SYS_io_getevents,ctx,1,1,&ev,&timeout); if(n!=1||ev.res!=(long)sizeof(expected)||memcmp(actual,expected,sizeof(expected))) result=-1; }
        }
        if(fd>=0) syscall(SYS_close,fd);
    }
    if(ctx) syscall(SYS_io_destroy,ctx);
    return result<0?-1:0;
}

static long test_syscall(const char *name, long nr, struct probe_result *out) {
    errno=0;
    long r=-1;
    if(!strcmp(name,"lseek") || !strcmp(name,"ftruncate") || !strcmp(name,"fsync") ||
       !strcmp(name,"fdatasync") || !strcmp(name,"fadvise64") || !strcmp(name,"sync_file_range")) {
        r=test_file_contracts(name,nr); if(r!=0) goto fail; out->value=r; return 0;
    }
    if(!strcmp(name,"getpid") || !strcmp(name,"getppid") || !strcmp(name,"getuid") || !strcmp(name,"geteuid") || !strcmp(name,"getgid") || !strcmp(name,"getegid") || !strcmp(name,"gettid") || !strcmp(name,"getpgrp")) {
        r=syscall(nr); if(r<0) goto fail; out->value=r; return 0;
    }
    if(!strcmp(name,"getpgid") || !strcmp(name,"getsid")) {
        r=syscall(nr,0); if(r<0) goto fail; out->value=r; return 0;
    }
    if(!strcmp(name,"getresuid")) { uid_t a,b,c; r=syscall(nr,&a,&b,&c); if(r!=0) goto fail; out->value=(long)a; return 0; }
    if(!strcmp(name,"getresgid")) { gid_t a,b,c; r=syscall(nr,&a,&b,&c); if(r!=0) goto fail; out->value=(long)a; return 0; }
    if(!strcmp(name,"getgroups")) { r=syscall(nr,0,NULL); if(r<0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"getresuid32")) { uid_t a,b,c; r=syscall(nr,&a,&b,&c); if(r!=0) goto fail; out->value=(long)a; return 0; }
    if(!strcmp(name,"getresgid32")) { gid_t a,b,c; r=syscall(nr,&a,&b,&c); if(r!=0) goto fail; out->value=(long)a; return 0; }
    if(!strcmp(name,"setuid")) { uid_t u=getuid(); r=syscall(nr,u); if(r!=0||getuid()!=u) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"setgid")) { gid_t g=getgid(); r=syscall(nr,g); if(r!=0||getgid()!=g) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"setreuid")) { uid_t u=getuid(),e=geteuid(); r=syscall(nr,u,e); if(r!=0||getuid()!=u||geteuid()!=e) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"setregid")) { gid_t g=getgid(),e=getegid(); r=syscall(nr,g,e); if(r!=0||getgid()!=g||getegid()!=e) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"setresuid")) { uid_t a,b,c; syscall(SYS_getresuid,&a,&b,&c); r=syscall(nr,a,b,c); if(r!=0) goto fail; uid_t x,y,z; syscall(SYS_getresuid,&x,&y,&z); if(x!=a||y!=b||z!=c) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"setresgid")) { gid_t a,b,c; syscall(SYS_getresgid,&a,&b,&c); r=syscall(nr,a,b,c); if(r!=0) goto fail; gid_t x,y,z; syscall(SYS_getresgid,&x,&y,&z); if(x!=a||y!=b||z!=c) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"setgroups")) { int n=(int)syscall(SYS_getgroups,0,NULL); if(n<0) goto fail; gid_t *g=calloc((size_t)n+1,sizeof(*g)); if(!g) goto fail; if(n&&syscall(SYS_getgroups,n,g)!=n) { free(g); goto fail; } r=syscall(nr,n,g); free(g); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"clone")) { pid_t child=(pid_t)syscall(nr,(unsigned long)SIGCHLD,NULL,NULL,NULL,0); if(child<0) goto fail; if(child==0) syscall(SYS_exit,29); int st=0; if(waitpid(child,&st,0)!=child||!WIFEXITED(st)||WEXITSTATUS(st)!=29) goto fail; out->value=child; return 0; }
    if(!strcmp(name,"clone3")) { struct clone_args args; memset(&args,0,sizeof(args)); args.exit_signal=SIGCHLD; pid_t child=(pid_t)syscall(nr,&args,sizeof(args)); if(child<0) goto fail; if(child==0) syscall(SYS_exit,29); int st=0; if(waitpid(child,&st,0)!=child||!WIFEXITED(st)||WEXITSTATUS(st)!=29) goto fail; out->value=child; return 0; }
    if(!strcmp(name,"setfsuid")) { uid_t old=(uid_t)syscall(nr,(uid_t)-1); r=syscall(nr,old); if(r!=(long)old) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"setfsgid")) { gid_t old=(gid_t)syscall(nr,(gid_t)-1); r=syscall(nr,old); if(r!=(long)old) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"setpgid")) { r=syscall(nr,0,0); if(r!=0||getpgrp()!=getpid()) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"setsid")) { r=syscall(nr); if(r!=getpid()||getsid(0)!=getpid()) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"kill")) { r=syscall(nr,getpid(),0); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"tkill")) { r=syscall(nr,syscall(SYS_gettid),0); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"tgkill")) { r=syscall(nr,getpid(),syscall(SYS_gettid),0); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"setrlimit")) { struct rlimit lim; if(syscall(SYS_getrlimit,RLIMIT_NOFILE,&lim)!=0) goto fail; r=syscall(nr,RLIMIT_NOFILE,&lim); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"sched_setparam")) { struct sched_param p; if(syscall(SYS_sched_getparam,0,&p)!=0) goto fail; r=syscall(nr,0,&p); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"sched_setscheduler")) { int policy=(int)syscall(SYS_sched_getscheduler,0); struct sched_param p; if(policy<0||syscall(SYS_sched_getparam,0,&p)!=0) goto fail; r=syscall(nr,0,policy,&p); if(r!=policy) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"sched_setaffinity")) { cpu_set_t set; CPU_ZERO(&set); if(syscall(SYS_sched_getaffinity,0,sizeof(set),&set)<=0) goto fail; r=syscall(nr,0,sizeof(set),&set); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"ioprio_set")) { int pri=(int)syscall(SYS_ioprio_get,1,0); if(pri<0) goto fail; r=syscall(nr,1,0,pri); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"capget")||!strcmp(name,"capset")) { struct __user_cap_header_struct h={.version=_LINUX_CAPABILITY_VERSION_3,.pid=0}; struct __user_cap_data_struct d[2]; memset(d,0,sizeof(d)); if(syscall(SYS_capget,&h,d)!=0) goto fail; if(!strcmp(name,"capget")) { out->value=d[0].effective; return 0; } r=syscall(nr,&h,d); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"fork")) { pid_t child=(pid_t)syscall(nr); if(child<0) goto fail; if(child==0) _exit(31); int st=0; if(waitpid(child,&st,0)!=child||!WIFEXITED(st)||WEXITSTATUS(st)!=31) goto fail; out->value=child; return 0; }
    if(!strcmp(name,"vfork")) { pid_t child=vfork(); if(child<0) goto fail; if(child==0) _exit(31); int st=0; if(waitpid(child,&st,0)!=child||!WIFEXITED(st)||WEXITSTATUS(st)!=31) goto fail; out->value=child; return 0; }
    if(!strcmp(name,"exit")||!strcmp(name,"exit_group")) { pid_t child=fork(); if(child<0) goto fail; if(child==0) syscall(nr,37); int st=0; if(waitpid(child,&st,0)!=child||!WIFEXITED(st)||WEXITSTATUS(st)!=37) goto fail; out->value=37; return 0; }
    if(!strcmp(name,"execve")||!strcmp(name,"execveat")) { pid_t child=fork(); if(child<0) goto fail; if(child==0) { char *av[]={(char *)"true",NULL}; char *ev[]={NULL}; if(!strcmp(name,"execve")) syscall(nr,"/bin/true",av,ev); else syscall(nr,AT_FDCWD,"/bin/true",av,ev,0); _exit(127); } int st=0; if(waitpid(child,&st,0)!=child||!WIFEXITED(st)||WEXITSTATUS(st)!=0) goto fail; out->value=0; return 0; }
    if(!strcmp(name,"ptrace")) { r=syscall(nr,PTRACE_TRACEME,0,NULL,NULL); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"io_uring_enter")||!strcmp(name,"io_uring_register")) { r=test_iouring_syscall(name,nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"membarrier")) { r=syscall(nr,MEMBARRIER_CMD_QUERY,0); if(r<0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"seccomp")) { uint32_t action=SECCOMP_RET_ALLOW; r=syscall(nr,SECCOMP_GET_ACTION_AVAIL,0,&action); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"landlock_create_ruleset")) { r=syscall(nr,NULL,0,LANDLOCK_CREATE_RULESET_VERSION); if(r<=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"landlock_add_rule")) { struct landlock_ruleset_attr attr={.handled_access_fs=LANDLOCK_ACCESS_FS_READ_FILE}; int ruleset=(int)syscall(SYS_landlock_create_ruleset,&attr,sizeof(attr),0); int dir=(int)syscall(SYS_openat,AT_FDCWD,"/tmp",O_PATH|O_CLOEXEC,0); if(ruleset<0||dir<0) goto fail; struct landlock_path_beneath_attr rule={.allowed_access=LANDLOCK_ACCESS_FS_READ_FILE,.parent_fd=dir}; r=syscall(nr,ruleset,LANDLOCK_RULE_PATH_BENEATH,&rule,0); syscall(SYS_close,dir); syscall(SYS_close,ruleset); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"landlock_restrict_self")) { struct landlock_ruleset_attr attr={.handled_access_fs=LANDLOCK_ACCESS_FS_EXECUTE}; int fd=(int)syscall(SYS_landlock_create_ruleset,&attr,sizeof(attr),0); if(fd<0) goto fail; if(prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0)!=0) { syscall(SYS_close,fd); goto fail; } r=syscall(nr,fd,0); syscall(SYS_close,fd); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"unshare")) { r=syscall(nr,CLONE_NEWUSER); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"setns")) { int fd=(int)syscall(SYS_openat,AT_FDCWD,"/proc/self/ns/net",O_RDONLY|O_CLOEXEC,0); if(fd<0) goto fail; r=syscall(nr,fd,CLONE_NEWNET); syscall(SYS_close,fd); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"set_robust_list")) { struct robust_list_head *old=NULL; size_t oldlen=0; if(syscall(SYS_get_robust_list,0,&old,&oldlen)!=0) goto fail; struct robust_list_head head; memset(&head,0,sizeof(head)); r=syscall(nr,&head,sizeof(head)); if(r!=0) goto fail; struct robust_list_head *current=NULL; size_t len=0; if(syscall(SYS_get_robust_list,0,&current,&len)!=0||current!=&head||len!=sizeof(head)) goto fail; if(syscall(nr,old,oldlen)!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"keyctl")) { r=syscall(nr,KEYCTL_GET_KEYRING_ID,KEY_SPEC_SESSION_KEYRING,1); if(r<0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"add_key")) { char desc[64]; snprintf(desc,sizeof(desc),"abi-%ld",(long)getpid()); const char payload[]="probe"; r=syscall(nr,"user",desc,payload,sizeof(payload),KEY_SPEC_SESSION_KEYRING); if(r<0) goto fail; syscall(SYS_keyctl,KEYCTL_UNLINK,r,KEY_SPEC_SESSION_KEYRING); out->value=r; return 0; }
    if(!strcmp(name,"request_key")) { char desc[64]; snprintf(desc,sizeof(desc),"abi-request-%ld",(long)getpid()); const char payload[]="probe"; long key=syscall(SYS_add_key,"user",desc,payload,sizeof(payload),KEY_SPEC_SESSION_KEYRING); if(key<0) goto fail; r=syscall(nr,"user",desc,NULL,KEY_SPEC_SESSION_KEYRING); syscall(SYS_keyctl,KEYCTL_UNLINK,key,KEY_SPEC_SESSION_KEYRING); if(r!=key) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"membarrier")) { r=syscall(nr,MEMBARRIER_CMD_QUERY,0); if(r<0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"kcmp")) { int fd=(int)syscall(SYS_openat,AT_FDCWD,"/dev/null",O_RDONLY,0); if(fd<0) goto fail; r=syscall(nr,getpid(),getpid(),KCMP_FILE,fd,fd); syscall(SYS_close,fd); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"ioperm")) { r=syscall(nr,0,1,0); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"iopl")) { r=syscall(nr,0); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"mlockall")) { r=syscall(nr,MCL_CURRENT); if(r!=0) goto fail; syscall(SYS_munlockall); out->value=r; return 0; }
    if(!strcmp(name,"modify_ldt")) { unsigned char buf[256]; memset(buf,0,sizeof(buf)); r=syscall(nr,0,buf,sizeof(buf)); if(r<0||r>(long)sizeof(buf)) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"pause")||!strcmp(name,"rt_sigsuspend")) { r=test_interruptible_syscall(name,nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"name_to_handle_at")) { struct file_handle *handle=calloc(1,sizeof(*handle)+128); if(!handle) goto fail; handle->handle_bytes=128; int mount_id=0; r=syscall(nr,AT_FDCWD,"/tmp",handle,&mount_id,0); int e=errno; int ok=r==0&&handle->handle_bytes>0&&mount_id>0; free(handle); if(ok) { out->value=mount_id; return 0; } errno=e; goto fail; }
    if(!strcmp(name,"open_by_handle_at")) { struct file_handle *handle=calloc(1,sizeof(*handle)+128); if(!handle) goto fail; handle->handle_bytes=128; int mid=0,root=(int)syscall(SYS_openat,AT_FDCWD,"/tmp",O_RDONLY|O_DIRECTORY|O_CLOEXEC,0); if(root<0) { free(handle); goto fail; } if(syscall(SYS_name_to_handle_at,AT_FDCWD,"/tmp",handle,&mid,0)!=0) { int e=errno; syscall(SYS_close,root); free(handle); errno=e; goto fail; } r=syscall(nr,root,handle,O_RDONLY|O_CLOEXEC); int e=errno; syscall(SYS_close,root); free(handle); if(r<0) { errno=e; goto fail; } syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"epoll_ctl_old")||!strcmp(name,"epoll_wait_old")) { int ep=(int)syscall(SYS_epoll_create1,EPOLL_CLOEXEC),fd=(int)syscall(SYS_eventfd2,1,EFD_CLOEXEC|EFD_NONBLOCK); if(ep<0||fd<0) goto fail; struct epoll_event ev={.events=EPOLLIN,.data.fd=fd}; if(!strcmp(name,"epoll_ctl_old")) r=syscall(nr,ep,EPOLL_CTL_ADD,fd,&ev); else { if(syscall(SYS_epoll_ctl,ep,EPOLL_CTL_ADD,fd,&ev)!=0) r=-1; else r=syscall(nr,ep,&ev,1,0); } syscall(SYS_close,fd); syscall(SYS_close,ep); if(r<0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"sysfs")) { r=syscall(nr,3,"proc"); if(r<=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"rt_sigqueueinfo")) { siginfo_t info; memset(&info,0,sizeof(info)); info.si_signo=0; info.si_code=SI_QUEUE; info.si_pid=getpid(); info.si_uid=getuid(); r=syscall(nr,getpid(),0,&info); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"rt_tgsigqueueinfo")) { siginfo_t info; memset(&info,0,sizeof(info)); info.si_signo=0; info.si_code=SI_QUEUE; info.si_pid=getpid(); info.si_uid=getuid(); r=syscall(nr,getpid(),syscall(SYS_gettid),0,&info); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"rt_sigaction")) { struct sigaction old; r=syscall(nr,SIGUSR1,NULL,&old,sizeof(uint64_t)); if(r!=0) goto fail; out->value=old.sa_flags; return 0; }
    if(!strcmp(name,"lsm_get_self_attr")) { unsigned char storage[1024] __attribute__((aligned(8))); memset(storage,0,sizeof(storage)); size_t len=sizeof(storage); r=syscall(nr,LSM_ATTR_CURRENT,storage,&len,0); if(r!=0||len<sizeof(struct lsm_ctx)) goto fail; struct lsm_ctx *ctx=(struct lsm_ctx *)storage; if(ctx->len>len||ctx->ctx_len>len-sizeof(*ctx)) goto fail; out->value=ctx->id; return 0; }
    if(!strcmp(name,"personality")) { unsigned long current=(unsigned long)syscall(nr,0xffffffffUL); if((long)current<0) goto fail; r=syscall(nr,current); if(r!=(long)current) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"syslog")) { r=syscall(nr,10,NULL,0); if(r<0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"adjtimex")) { struct timex tx; memset(&tx,0,sizeof(tx)); r=syscall(nr,&tx); if(r<0||r>5) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"clock_adjtime")) { struct timex tx; memset(&tx,0,sizeof(tx)); r=syscall(nr,CLOCK_REALTIME,&tx); if(r<0||r>5) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"perf_event_open")) { struct perf_event_attr attr; memset(&attr,0,sizeof(attr)); attr.type=PERF_TYPE_SOFTWARE; attr.size=sizeof(attr); attr.config=PERF_COUNT_SW_TASK_CLOCK; attr.disabled=1; r=syscall(nr,&attr,0,-1,-1,PERF_FLAG_FD_CLOEXEC); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"open_tree")) { r=syscall(nr,AT_FDCWD,"/tmp",OPEN_TREE_CLONE|OPEN_TREE_CLOEXEC); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"open_tree_attr")) { struct mount_attr attr; memset(&attr,0,sizeof(attr)); r=syscall(nr,AT_FDCWD,"/tmp",OPEN_TREE_CLONE|OPEN_TREE_CLOEXEC,&attr,sizeof(attr)); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"fsopen")) { r=syscall(nr,"tmpfs",FSOPEN_CLOEXEC); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"fsconfig")||!strcmp(name,"fsmount")) { int fs=(int)syscall(SYS_fsopen,"tmpfs",FSOPEN_CLOEXEC); if(fs<0) goto fail; long cfg=syscall(SYS_fsconfig,fs,FSCONFIG_CMD_CREATE,NULL,NULL,0); if(cfg!=0) { syscall(SYS_close,fs); goto fail; } if(!strcmp(name,"fsconfig")) r=syscall(nr,fs,FSCONFIG_CMD_RECONFIGURE,NULL,NULL,0); else { r=syscall(nr,fs,FSMOUNT_CLOEXEC,0); if(r>=0) syscall(SYS_close,(int)r); } syscall(SYS_close,fs); if(r!=0&&strcmp(name,"fsmount")) goto fail; if(!strcmp(name,"fsmount")&&r<0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"fspick")) { r=syscall(nr,AT_FDCWD,"/tmp",FSPICK_CLOEXEC); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"mount_setattr")) { struct mount_attr attr; memset(&attr,0,sizeof(attr)); r=syscall(nr,AT_FDCWD,"/tmp",0,&attr,sizeof(attr)); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"chroot")) { r=syscall(nr,"/tmp"); if(r!=0||chdir("/")!=0) goto fail; struct stat st; if(stat("/",&st)!=0||!S_ISDIR(st.st_mode)) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"sched_yield")) { r=syscall(nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"uname")) { struct utsname u; r=syscall(nr,&u); if(r!=0 || !u.sysname[0]) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"sysinfo")) { struct sysinfo si; r=syscall(nr,&si); if(r!=0 || si.mem_unit==0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"gettimeofday")) { struct timeval tv; r=syscall(nr,&tv,NULL); if(r!=0 || tv.tv_usec<0 || tv.tv_usec>=1000000) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"clock_gettime") || !strcmp(name,"clock_getres")) { struct timespec ts; r=syscall(nr,CLOCK_REALTIME,&ts); if(r!=0 || ts.tv_nsec<0 || ts.tv_nsec>=1000000000L) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"getrandom")) { unsigned char b[16]; r=syscall(nr,b,sizeof(b),0); if(r!=(long)sizeof(b)) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"getcwd")) { char b[PATH_MAX]; r=syscall(nr,b,sizeof(b)); if(r<=0 || b[r-1]!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"getrlimit")) { struct rlimit lim; r=syscall(nr,RLIMIT_NOFILE,&lim); if(r!=0 || lim.rlim_cur>lim.rlim_max) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"prlimit64")) { struct rlimit lim; r=syscall(nr,0,RLIMIT_NOFILE,NULL,&lim); if(r!=0 || lim.rlim_cur>lim.rlim_max) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"getrusage")) { struct rusage ru; r=syscall(nr,RUSAGE_SELF,&ru); if(r!=0 || ru.ru_utime.tv_usec<0 || ru.ru_utime.tv_usec>=1000000) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"times")) { struct tms t; r=syscall(nr,&t); if(r<0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"getcpu")) { unsigned cpu=0,node=0; r=syscall(nr,&cpu,&node,NULL); if(r!=0) goto fail; out->value=(long)cpu; return 0; }
    if(!strcmp(name,"getpriority")) { errno=0; r=syscall(nr,PRIO_PROCESS,0); if(r==-1 && errno) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"prctl")) { r=syscall(nr,PR_GET_DUMPABLE,0,0,0,0); if(r<0 || r>2) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"arch_prctl")) { unsigned long fs=0; r=syscall(nr,0x1003,&fs); if(r!=0 || !fs) goto fail; out->value=(long)fs; return 0; }
    if(!strcmp(name,"umask")) { r=syscall(nr,0600); if(r<0 || r>0777) goto fail; syscall(nr,(mode_t)r); out->value=r; return 0; }
    if(!strcmp(name,"set_tid_address")) { int clear=0; r=syscall(nr,&clear); if(r<=0 || clear!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"get_robust_list")) { struct robust_list_head *head=NULL; size_t len=0; r=syscall(nr,0,&head,&len); if(r!=0 || !head || len<sizeof(*head)) goto fail; out->value=(long)len; return 0; }
    if(!strcmp(name,"getitimer")) { struct itimerval it; r=syscall(nr,ITIMER_REAL,&it); if(r!=0 || it.it_value.tv_usec<0 || it.it_value.tv_usec>=1000000) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"alarm")) { r=syscall(nr,0); if(r<0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"setitimer")) { struct itimerval it; memset(&it,0,sizeof(it)); r=syscall(nr,ITIMER_REAL,&it,NULL); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"nanosleep") || !strcmp(name,"clock_nanosleep")) { struct timespec zero={0,0},remain={0,0}; r=!strcmp(name,"nanosleep")?syscall(nr,&zero,&remain):syscall(nr,CLOCK_MONOTONIC,0,&zero,&remain); if(r!=0||remain.tv_sec!=0||remain.tv_nsec!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"time")) { time_t now=0; r=syscall(nr,&now); if(r<0||now!=(time_t)r) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"rt_sigpending")) { sigset_t pending; memset(&pending,0,sizeof(pending)); r=syscall(nr,&pending,sizeof(uint64_t)); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"rt_sigprocmask")) { sigset_t old; r=syscall(nr,SIG_SETMASK,NULL,&old,sizeof(uint64_t)); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"rt_sigtimedwait")) { sigset_t empty; sigemptyset(&empty); struct timespec zero={0,0}; errno=0; r=syscall(nr,&empty,NULL,&zero,sizeof(uint64_t)); if(r!=-1||errno!=EAGAIN) goto fail; out->value=0; return 0; }
    if(!strcmp(name,"sigaltstack")) { stack_t old; r=syscall(nr,NULL,&old); if(r!=0||old.ss_flags&~(SS_DISABLE|SS_ONSTACK)) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"signalfd4") || !strcmp(name,"signalfd")) { sigset_t mask; sigemptyset(&mask); sigaddset(&mask,SIGUSR1); (void)sigprocmask(SIG_BLOCK,&mask,NULL); int fd=(int)(!strcmp(name,"signalfd4")?syscall(nr,-1,&mask,sizeof(uint64_t),SFD_CLOEXEC|SFD_NONBLOCK):syscall(nr,-1,&mask,sizeof(uint64_t))); if(fd<0) goto fail; syscall(SYS_close,fd); out->value=fd; return 0; }
    if(!strcmp(name,"brk")) { r=syscall(nr,0); if(r<=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"mmap")) { r=syscall(nr,NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); if(r<0) goto fail; memset((void *)r,0x5a,4096); if(syscall(SYS_munmap,(void *)r,4096)!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"msync")) { int fd=(int)syscall(SYS_openat,AT_FDCWD,temp_probe_path,O_RDWR|O_CLOEXEC,0); if(fd<0||syscall(SYS_ftruncate,fd,4096)!=0) goto fail; void *p=(void *)syscall(SYS_mmap,NULL,4096,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0); if(p==MAP_FAILED) { syscall(SYS_close,fd); goto fail; } char actual[12]; memcpy(p,"msync-probe",12); r=syscall(nr,p,4096,MS_SYNC); int ok=r==0&&syscall(SYS_pread64,fd,actual,12,0)==12&&!memcmp(actual,"msync-probe",12); syscall(SYS_munmap,p,4096); syscall(SYS_close,fd); if(!ok) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"mremap")) { void *p=(void *)syscall(SYS_mmap,NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); if(p==MAP_FAILED) goto fail; r=syscall(nr,p,4096,8192,MREMAP_MAYMOVE); if(r<0) { syscall(SYS_munmap,p,4096); goto fail; } if(syscall(SYS_munmap,(void *)r,8192)!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"mseal")) { void *p=(void *)syscall(SYS_mmap,NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); if(p==MAP_FAILED) goto fail; r=syscall(nr,p,4096,0); if(r!=0) { syscall(SYS_munmap,p,4096); goto fail; } out->value=r; return 0; }
    if(!strcmp(name,"map_shadow_stack")) { r=syscall(nr,0,4096,SHADOW_STACK_SET_TOKEN); if(r<0) goto fail; syscall(SYS_munmap,(void *)r,4096); out->value=r; return 0; }
    if(!strcmp(name,"mlock")||!strcmp(name,"munlock")) { void *p=(void *)syscall(SYS_mmap,NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); if(p==MAP_FAILED) goto fail; if(!strcmp(name,"munlock")&&syscall(SYS_mlock,p,4096)!=0) { syscall(SYS_munmap,p,4096); goto fail; } r=syscall(nr,p,4096); syscall(SYS_munlock,p,4096); syscall(SYS_munmap,p,4096); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"munlockall")) { r=syscall(nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"pkey_alloc")) { r=syscall(nr,0,0); if(r<0) goto fail; syscall(SYS_pkey_free,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"pkey_free")) { int key=(int)syscall(SYS_pkey_alloc,0,0); if(key<0) goto fail; r=syscall(nr,key); if(r!=0) syscall(SYS_pkey_free,key); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"pkey_mprotect")) { int key=(int)syscall(SYS_pkey_alloc,0,0); if(key<0) goto fail; void *p=(void *)syscall(SYS_mmap,NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); if(p==MAP_FAILED) { syscall(SYS_pkey_free,key); goto fail; } r=syscall(nr,p,4096,PROT_READ|PROT_WRITE,key); syscall(SYS_munmap,p,4096); syscall(SYS_pkey_free,key); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"futex_waitv")) { int word=0; struct futex_waitv waitv={.val=1,.uaddr=(uintptr_t)&word,.flags=FUTEX_32,.__reserved=0}; struct timespec zero={0,0}; errno=0; r=syscall(nr,&waitv,1,0,&zero,CLOCK_MONOTONIC); if(r!=-1||errno!=EAGAIN) goto fail; out->value=0; return 0; }
    if(!strcmp(name,"mbind")) { void *p=(void *)syscall(SYS_mmap,NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); if(p==MAP_FAILED) goto fail; r=syscall(nr,p,4096,MPOL_DEFAULT,NULL,0,0); syscall(SYS_munmap,p,4096); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"move_pages")) { void *p=(void *)syscall(SYS_mmap,NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); if(p==MAP_FAILED) goto fail; *(volatile char *)p=1; void *pages[]={p}; int status=-1; r=syscall(nr,0,1,pages,NULL,&status,0); syscall(SYS_munmap,p,4096); if(r!=0) goto fail; if(status<0) { errno=-status; goto fail; } out->value=status; return 0; }
    if(!strcmp(name,"migrate_pages")) { unsigned cpu=0,node=0; if(syscall(SYS_getcpu,&cpu,&node,NULL)!=0) goto fail; unsigned long oldmask[16]={0},newmask[16]={0}; if(node>=sizeof(oldmask)*8) goto fail; oldmask[node/ (sizeof(unsigned long)*8)]|=1UL<<(node%(sizeof(unsigned long)*8)); newmask[node/(sizeof(unsigned long)*8)]|=1UL<<(node%(sizeof(unsigned long)*8)); r=syscall(nr,getpid(),sizeof(oldmask)*8,oldmask,newmask); if(r<0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"process_madvise")) { int pidfd=(int)syscall(SYS_pidfd_open,getpid(),0); void *p=(void *)syscall(SYS_mmap,NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); if(pidfd<0||p==MAP_FAILED) goto fail; struct iovec iov={.iov_base=p,.iov_len=4096}; r=syscall(nr,pidfd,&iov,1,MADV_NORMAL,0); syscall(SYS_close,pidfd); syscall(SYS_munmap,p,4096); if(r!=4096) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"mlock2")) { void *p=(void *)syscall(SYS_mmap,NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); if(p==MAP_FAILED) goto fail; r=syscall(nr,p,4096,MLOCK_ONFAULT); syscall(SYS_munlock,p,4096); syscall(SYS_munmap,p,4096); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"close_range")) { r=syscall(nr,50000u,50001u,0); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"openat2")) { struct open_how how={.flags=O_RDONLY|O_CLOEXEC,.mode=0,.resolve=0}; r=syscall(nr,AT_FDCWD,"/dev/null",&how,sizeof(how)); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"io_uring_setup")) { struct io_uring_params p; memset(&p,0,sizeof(p)); r=syscall(nr,2,&p); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"userfaultfd")) { r=syscall(nr,O_CLOEXEC|O_NONBLOCK); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"memfd_secret")) { r=syscall(nr,0); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"mprotect") || !strcmp(name,"munmap") || !strcmp(name,"mincore") || !strcmp(name,"madvise")) {
        void *p=(void *)syscall(SYS_mmap,NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); if(p==MAP_FAILED) goto fail;
        if(!strcmp(name,"mprotect")) { r=syscall(nr,p,4096,PROT_READ); if(r==0) syscall(SYS_mprotect,p,4096,PROT_READ|PROT_WRITE); }
        else if(!strcmp(name,"munmap")) { r=syscall(nr,p,4096); p=MAP_FAILED; }
        else if(!strcmp(name,"mincore")) { unsigned char vec=0; r=syscall(nr,p,4096,&vec); }
        else { r=syscall(nr,p,4096,MADV_NORMAL); }
        if(p!=MAP_FAILED) syscall(SYS_munmap,p,4096);
        if(r!=0) goto fail;
        out->value=r; return 0;
    }
    if(!strcmp(name,"futex")) { int word=0; r=syscall(nr,&word,FUTEX_WAKE_PRIVATE,1,NULL,NULL,0); if(r<0 || r>1) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"stat") || !strcmp(name,"lstat")) { struct stat st; r=syscall(nr,"/tmp",&st); if(r!=0 || !S_ISDIR(st.st_mode)) goto fail; out->value=st.st_ino; return 0; }
    if(!strcmp(name,"newfstatat")) { struct stat st; r=syscall(nr,AT_FDCWD,"/tmp",&st,0); if(r!=0 || !S_ISDIR(st.st_mode)) goto fail; out->value=st.st_ino; return 0; }
    if(!strcmp(name,"statx")) { struct statx st; memset(&st,0,sizeof(st)); r=syscall(nr,AT_FDCWD,"/tmp",AT_STATX_SYNC_AS_STAT,STATX_BASIC_STATS,&st); if(r!=0 || !S_ISDIR(st.stx_mode)) goto fail; out->value=st.stx_ino; return 0; }
    if(!strcmp(name,"statfs")) { struct statfs st; r=syscall(nr,"/tmp",&st); if(r!=0 || st.f_type==0) goto fail; out->value=st.f_type; return 0; }
    if(!strcmp(name,"fstatfs")) { int fd=(int)syscall(SYS_openat,AT_FDCWD,"/tmp",O_RDONLY|O_DIRECTORY,0); struct statfs st; if(fd<0) goto fail; r=syscall(nr,fd,&st); syscall(SYS_close,fd); if(r!=0||st.f_type==0) goto fail; out->value=st.f_type; return 0; }
    if(!strcmp(name,"file_getattr")||!strcmp(name,"file_setattr")) { int fd=(int)syscall(SYS_openat,AT_FDCWD,temp_probe_path,O_PATH|O_CLOEXEC,0); if(fd<0) goto fail; struct file_attr attr; memset(&attr,0,sizeof(attr)); long got=syscall(SYS_file_getattr,fd,&attr,FILE_ATTR_SIZE_VER0,0); if(got!=0) { int e=errno; syscall(SYS_close,fd); if(e==EINVAL||e==EOPNOTSUPP||e==ENOTSUP) { out->status=3; out->error=e; return 3; } errno=e; goto fail; } if(!strcmp(name,"file_setattr")) { r=syscall(nr,fd,&attr,FILE_ATTR_SIZE_VER0,0); if(r==0) { struct file_attr after; memset(&after,0,sizeof(after)); if(syscall(SYS_file_getattr,fd,&after,FILE_ATTR_SIZE_VER0,0)!=0||after.fa_xflags!=attr.fa_xflags||after.fa_projid!=attr.fa_projid) r=-1; } } else { r=syscall(nr,fd,&attr,FILE_ATTR_SIZE_VER0,0); } int e=errno; syscall(SYS_close,fd); if(r!=0) { if(e==EINVAL||e==EOPNOTSUPP||e==ENOTSUP) { out->status=3; out->error=e; return 3; } errno=e; goto fail; } out->value=attr.fa_xflags; return 0; }
    if(!strcmp(name,"cachestat")) { int fd=(int)syscall(SYS_openat,AT_FDCWD,temp_probe_path,O_RDONLY|O_CLOEXEC,0); if(fd<0) goto fail; struct cachestat_range range={.off=0,.len=4096}; struct cachestat cs; memset(&cs,0,sizeof(cs)); r=syscall(nr,fd,&range,&cs,0); syscall(SYS_close,fd); if(r!=0||cs.nr_cache>1) goto fail; out->value=cs.nr_cache; return 0; }
    if(!strcmp(name,"statmount")||!strcmp(name,"listmount")) {
        struct statx stx; memset(&stx,0,sizeof(stx)); if(syscall(SYS_statx,AT_FDCWD,"/tmp",AT_STATX_SYNC_AS_STAT,STATX_MNT_ID,&stx)!=0) goto fail;
        struct mnt_id_req req; memset(&req,0,sizeof(req)); req.size=MNT_ID_REQ_SIZE_VER0;
        if(!strcmp(name,"statmount")) { unsigned char storage[1024] __attribute__((aligned(8))); memset(storage,0,sizeof(storage)); int fd=(int)syscall(SYS_openat,AT_FDCWD,"/tmp",O_PATH|O_CLOEXEC,0); if(fd<0) goto fail; req.size=sizeof(req); req.mnt_fd=(uint32_t)fd; req.param=STATMOUNT_SB_BASIC|STATMOUNT_MNT_BASIC; r=syscall(nr,&req,storage,sizeof(storage),STATMOUNT_BY_FD); syscall(SYS_close,fd); struct statmount *sm=(struct statmount *)storage; if(r<0||sm->size<sizeof(*sm)||!sm->mnt_id) goto fail; out->value=sm->mnt_id; return 0; }
        else { uint64_t ids[32]; req.mnt_id=LSMT_ROOT; r=syscall(nr,&req,ids,32,0); if(r<=0) goto fail; out->value=r; return 0; }
    }
    if(!strcmp(name,"listns")) { struct ns_id_req req; uint64_t ids[64]; memset(&req,0,sizeof(req)); req.size=sizeof(req); r=syscall(nr,&req,ids,64,0); if(r>0) { out->value=r; return 0; } memset(&req,0,sizeof(req)); memset(ids,0,sizeof(ids)); req.size=sizeof(req); req.ns_type=USER_NS; req.user_ns_id=LISTNS_CURRENT_USER; r=syscall(nr,&req,ids,sizeof(ids),0); if(r>0) { out->value=r; return 0; } if(r==0&&ids[0]!=0) { out->value=1; return 0; } if(r==0) { out->status=3; out->error=0; return 3; } goto fail; }
    if(!strcmp(name,"access")) { r=syscall(nr,"/tmp",R_OK|X_OK); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"faccessat")) { r=syscall(nr,AT_FDCWD,"/tmp",R_OK|X_OK); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"faccessat2")) { r=syscall(nr,AT_FDCWD,"/tmp",R_OK|X_OK,0); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"semget")||!strcmp(name,"semop")||!strcmp(name,"semtimedop")||!strcmp(name,"semctl")||!strcmp(name,"msgget")||!strcmp(name,"msgsnd")||!strcmp(name,"msgrcv")||!strcmp(name,"msgctl")||!strcmp(name,"shmget")||!strcmp(name,"shmat")||!strcmp(name,"shmdt")||!strcmp(name,"shmctl")) { r=test_sysv_ipc(name,nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"mq_open")||!strcmp(name,"mq_unlink")||!strcmp(name,"mq_getsetattr")||!strcmp(name,"mq_timedsend")||!strcmp(name,"mq_timedreceive")||!strcmp(name,"mq_notify")) { r=test_mqueue_syscall(name,nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"fchroot")) { r=test_path_syscall(name,nr); if(r!=0) { if(errno==EINVAL) { out->status=3; out->error=errno; return 3; } goto fail; } out->value=r; return 0; }
    if(!strcmp(name,"mkdir")||!strcmp(name,"mkdirat")||!strcmp(name,"rmdir")||!strcmp(name,"unlink")||!strcmp(name,"unlinkat")||!strcmp(name,"rename")||!strcmp(name,"renameat")||!strcmp(name,"renameat2")||!strcmp(name,"link")||!strcmp(name,"linkat")||!strcmp(name,"symlink")||!strcmp(name,"symlinkat")||!strcmp(name,"chmod")||!strcmp(name,"fchmodat")||!strcmp(name,"fchmodat2")||!strcmp(name,"chown")||!strcmp(name,"lchown")||!strcmp(name,"fchown")||!strcmp(name,"fchownat")||!strcmp(name,"utime")||!strcmp(name,"utimes")||!strcmp(name,"futimesat")||!strcmp(name,"utimensat")||!strcmp(name,"mknod")||!strcmp(name,"mknodat")||!strcmp(name,"truncate")||!strcmp(name,"chdir")||!strcmp(name,"fchdir")) { r=test_path_syscall(name,nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"readlink")) { char b[PATH_MAX]; r=syscall(nr,"/proc/self/exe",b,sizeof(b)); if(r<=0 || r>=(long)sizeof(b)) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"readlinkat")) { char b[PATH_MAX]; r=syscall(nr,AT_FDCWD,"/proc/self/exe",b,sizeof(b)); if(r<=0 || r>=(long)sizeof(b)) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"open") || !strcmp(name,"openat")) {
        r=!strcmp(name,"open")?syscall(nr,"/dev/null",O_RDONLY):syscall(nr,AT_FDCWD,"/dev/null",O_RDONLY|O_CLOEXEC,0);
        if(r<0) goto fail;
        int fd=(int)r;
        if(syscall(SYS_close,fd)!=0) goto fail;
        out->value=fd; return 0;
    }
    if(!strcmp(name,"creat")) { r=syscall(nr,temp_probe_path,0600); if(r<0) goto fail; int fd=(int)r; syscall(SYS_close,fd); out->value=fd; return 0; }
    if(!strcmp(name,"readv")||!strcmp(name,"writev")||!strcmp(name,"preadv")||!strcmp(name,"pwritev")||!strcmp(name,"preadv2")||!strcmp(name,"pwritev2")||!strcmp(name,"pread64")||!strcmp(name,"pwrite64")) { r=test_vector_file_syscall(name,nr); if(r!=0) goto fail; out->value=sizeof("vector-abi"); return 0; }
    if(!strcmp(name,"sendfile")) { int in=(int)syscall(SYS_openat,AT_FDCWD,temp_probe_path,O_RDWR|O_TRUNC,0),outfd=(int)syscall(SYS_openat,AT_FDCWD,"/dev/null",O_WRONLY,0); if(in<0||outfd<0) goto fail; char b='s'; syscall(SYS_write,in,&b,1); off_t off=0; r=syscall(nr,outfd,in,&off,1); syscall(SYS_close,in); syscall(SYS_close,outfd); if(r!=1||off!=1) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"read") || !strcmp(name,"write") || !strcmp(name,"lseek") || !strcmp(name,"ftruncate") || !strcmp(name,"fstat") || !strcmp(name,"fsync") || !strcmp(name,"fdatasync") || !strcmp(name,"fchmod") || !strcmp(name,"flock") || !strcmp(name,"fcntl") || !strcmp(name,"close")) {
        int fd=(int)syscall(SYS_openat,AT_FDCWD,temp_probe_path,O_RDWR|O_CLOEXEC,0); if(fd<0) goto fail;
        if(!strcmp(name,"read")) { char b[1]; r=syscall(nr,fd,b,sizeof(b)); if(r<0 || r>1) goto file_fail; }
        else if(!strcmp(name,"write")) { const char b='x'; r=syscall(nr,fd,&b,1); if(r!=1) goto file_fail; }
        else if(!strcmp(name,"lseek")) { r=syscall(nr,fd,0,SEEK_SET); if(r!=0) goto file_fail; }
        else if(!strcmp(name,"ftruncate")) { r=syscall(nr,fd,0); if(r!=0) goto file_fail; }
        else if(!strcmp(name,"fstat")) { struct stat st; r=syscall(nr,fd,&st); if(r!=0 || !S_ISREG(st.st_mode)) goto file_fail; out->value=st.st_size; }
        else if(!strcmp(name,"fsync") || !strcmp(name,"fdatasync")) { r=syscall(nr,fd); if(r!=0) goto file_fail; }
        else if(!strcmp(name,"fchmod")) { r=syscall(nr,fd,0600); if(r!=0) goto file_fail; }
        else if(!strcmp(name,"flock")) { r=syscall(nr,fd,LOCK_EX|LOCK_NB); if(r!=0) goto file_fail; syscall(SYS_flock,fd,LOCK_UN); }
        else if(!strcmp(name,"fcntl")) { r=syscall(nr,fd,F_GETFD); if(r<0) goto file_fail; }
        else { r=syscall(nr,fd); if(r!=0) goto file_fail; }
        if(strcmp(name,"fstat")) out->value=r;
        if(strcmp(name,"close")) syscall(SYS_close,fd);
        return 0;
file_fail: { int e=errno; syscall(SYS_close,fd); errno=e; goto fail; }
    }
    if(!strcmp(name,"getdents64")) { char b[4096]; int fd=(int)syscall(SYS_openat,AT_FDCWD,"/tmp",O_RDONLY|O_DIRECTORY|O_CLOEXEC,0); if(fd<0) goto fail; r=syscall(nr,fd,b,sizeof(b)); syscall(SYS_close,fd); if(r<=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"lookup_dcookie")) { struct linux_dirent64_probe *de; char entries[4096],namebuf[PATH_MAX]; int fd=(int)syscall(SYS_openat,AT_FDCWD,"/tmp",O_RDONLY|O_DIRECTORY|O_CLOEXEC,0); if(fd<0) goto fail; long bytes=syscall(SYS_getdents64,fd,entries,sizeof(entries)); syscall(SYS_close,fd); if(bytes<(long)offsetof(struct linux_dirent64_probe,name)+1) goto fail; de=(void *)entries; if(de->reclen<offsetof(struct linux_dirent64_probe,name)+1||de->off==0) goto fail; r=syscall(nr,(uint64_t)de->off,namebuf,sizeof(namebuf)); if(r<=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"getdents")) { char b[4096]; int fd=(int)syscall(SYS_openat,AT_FDCWD,"/tmp",O_RDONLY|O_DIRECTORY|O_CLOEXEC,0); if(fd<0) goto fail; r=syscall(nr,fd,b,sizeof(b)); syscall(SYS_close,fd); if(r<=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"ioctl")) { int p[2],bytes=-1; if(syscall(SYS_pipe2,p,O_CLOEXEC)!=0) goto fail; r=syscall(nr,p[0],FIONREAD,&bytes); syscall(SYS_close,p[0]); syscall(SYS_close,p[1]); if(r!=0||bytes!=0) goto fail; out->value=bytes; return 0; }
    if(!strcmp(name,"quotactl_fd")) { int fd=(int)syscall(SYS_openat,AT_FDCWD,temp_probe_path,O_RDONLY|O_CLOEXEC,0); if(fd<0) goto fail; int fmt=0; r=syscall(nr,fd,QCMD(Q_GETFMT,USRQUOTA),0,&fmt); int e=errno; syscall(SYS_close,fd); if(r!=0) { errno=e; if(e==ENOTBLK||e==ENOTTY||e==EOPNOTSUPP) { out->status=3; out->error=e; return 3; } goto fail; } out->value=fmt; return 0; }
    if(!strcmp(name,"quotactl")) { int fmt=0; r=syscall(nr,QCMD(Q_GETFMT,USRQUOTA),"/tmp",0,&fmt); if(r!=0) { if(errno==EINVAL||errno==ENOTBLK||errno==ENOTTY||errno==EOPNOTSUPP) { out->status=3; out->error=errno; return 3; } goto fail; } out->value=fmt; return 0; }
    if(!strcmp(name,"ustat")) { struct stat st; if(stat("/tmp",&st)!=0) goto fail; struct { long f_tfree; unsigned long f_tinode; char f_fname[6]; char f_fpack[6]; } data; memset(&data,0,sizeof(data)); r=syscall(nr,st.st_dev,&data); if(r!=0) { if(errno==EINVAL||errno==ENODEV||errno==EOPNOTSUPP) { out->status=3; out->error=errno; return 3; } goto fail; } out->value=data.f_tinode; return 0; }
    if(!strcmp(name,"io_setup")||!strcmp(name,"io_destroy")||!strcmp(name,"io_getevents")||!strcmp(name,"io_pgetevents")||!strcmp(name,"io_submit")) { r=test_aio_syscall(name,nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"fanotify_init")) { r=syscall(nr,FAN_CLOEXEC|FAN_NONBLOCK,O_RDONLY|O_LARGEFILE); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"fanotify_mark")) { int fan=(int)syscall(SYS_fanotify_init,FAN_CLOEXEC|FAN_NONBLOCK,O_RDONLY|O_LARGEFILE); int fd=(int)syscall(SYS_openat,AT_FDCWD,temp_probe_path,O_RDONLY|O_CLOEXEC,0); if(fan<0||fd<0) goto fail; r=syscall(nr,fan,FAN_MARK_ADD|FAN_MARK_INODE,FAN_ATTRIB,fd,NULL); if(r==0) syscall(SYS_fanotify_mark,fan,FAN_MARK_REMOVE|FAN_MARK_INODE,FAN_ATTRIB,fd,NULL); syscall(SYS_close,fan); syscall(SYS_close,fd); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"splice")||!strcmp(name,"tee")||!strcmp(name,"vmsplice")) { r=test_pipe_transfer_syscall(name,nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"pipe") || !strcmp(name,"pipe2")) { int p[2]; r=!strcmp(name,"pipe")?syscall(nr,p):syscall(nr,p,O_CLOEXEC); if(r!=0) goto fail; char a='a',b=0; if(syscall(SYS_write,p[1],&a,1)!=1 || syscall(SYS_read,p[0],&b,1)!=1 || a!=b) goto fail; syscall(SYS_close,p[0]); syscall(SYS_close,p[1]); out->value=1; return 0; }
    if(!strcmp(name,"socket")) { r=syscall(nr,AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"socketpair")) { int p[2]; r=syscall(nr,AF_UNIX,SOCK_STREAM,0,p); if(r!=0) goto fail; char a='s',b=0; if(syscall(SYS_write,p[0],&a,1)!=1 || syscall(SYS_read,p[1],&b,1)!=1 || b!=a) goto fail; syscall(SYS_close,p[0]); syscall(SYS_close,p[1]); out->value=1; return 0; }
    if(!strcmp(name,"bind")||!strcmp(name,"listen")||!strcmp(name,"connect")||!strcmp(name,"accept")||!strcmp(name,"accept4")||!strcmp(name,"sendto")||!strcmp(name,"recvfrom")||!strcmp(name,"sendmsg")||!strcmp(name,"recvmsg")||!strcmp(name,"sendmmsg")||!strcmp(name,"recvmmsg")||!strcmp(name,"shutdown")||!strcmp(name,"setsockopt")||!strcmp(name,"getsockopt")||!strcmp(name,"getsockname")||!strcmp(name,"getpeername")) { r=test_socket_syscall(name,nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"dup")) { int fd=(int)syscall(SYS_openat,AT_FDCWD,"/dev/null",O_RDONLY,0); if(fd<0) goto fail; r=syscall(nr,fd); syscall(SYS_close,fd); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"dup2") || !strcmp(name,"dup3")) { int fd=(int)syscall(SYS_openat,AT_FDCWD,"/dev/null",O_RDONLY,0); if(fd<0) goto fail; int target=fd+16; r=!strcmp(name,"dup2")?syscall(nr,fd,target):syscall(nr,fd,target,O_CLOEXEC); syscall(SYS_close,fd); if(r!=target) goto fail; syscall(SYS_close,target); out->value=r; return 0; }
    if(!strcmp(name,"epoll_create1")) { r=syscall(nr,EPOLL_CLOEXEC); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"epoll_pwait2")) { int ep=(int)syscall(SYS_epoll_create1,EPOLL_CLOEXEC); if(ep<0) goto fail; struct epoll_event ev; struct timespec zero={0,0}; r=syscall(nr,ep,&ev,1,&zero,NULL,sizeof(uint64_t)); syscall(SYS_close,ep); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"epoll_ctl") || !strcmp(name,"epoll_wait") || !strcmp(name,"epoll_pwait")) {
        int ep=(int)syscall(SYS_epoll_create1,EPOLL_CLOEXEC); if(ep<0) goto fail;
        if(!strcmp(name,"epoll_ctl")) { int pp[2]; if(syscall(SYS_pipe2,pp,O_CLOEXEC)!=0) { syscall(SYS_close,ep); goto fail; } char byte='e'; syscall(SYS_write,pp[1],&byte,1); struct epoll_event ev={.events=EPOLLIN,.data.fd=pp[0]}; r=syscall(nr,ep,EPOLL_CTL_ADD,pp[0],&ev); if(r==0) { struct epoll_event got; if(syscall(SYS_epoll_wait,ep,&got,1,0)!=1 || !(got.events&EPOLLIN)) r=-1; } syscall(SYS_close,pp[0]); syscall(SYS_close,pp[1]); }
        else { struct epoll_event ev; r=syscall(nr,ep,&ev,1,0,NULL,0); if(r!=0) r=-1; }
        syscall(SYS_close,ep); if(r!=0) goto fail; out->value=r; return 0;
    }
    if(!strcmp(name,"poll") || !strcmp(name,"ppoll")) {
        int fd=(int)syscall(SYS_openat,AT_FDCWD,"/dev/null",O_RDONLY,0); struct pollfd p={.fd=fd,.events=POLLIN}; struct timespec zero={0,0};
        r=!strcmp(name,"poll")?syscall(nr,&p,1,0):syscall(nr,&p,1,&zero,NULL,sizeof(uint64_t)); syscall(SYS_close,fd);
        if(r!=1 || !(p.revents&POLLIN)) goto fail;
        out->value=r; return 0;
    }
    if(!strcmp(name,"select") || !strcmp(name,"pselect6")) {
        int fd=(int)syscall(SYS_openat,AT_FDCWD,"/dev/null",O_RDONLY,0); fd_set set; FD_ZERO(&set); FD_SET(fd,&set);
        struct timeval tv={0,0}; struct timespec ts={0,0};
        r=!strcmp(name,"select")?syscall(nr,fd+1,&set,NULL,NULL,&tv):syscall(nr,fd+1,&set,NULL,NULL,&ts,NULL); syscall(SYS_close,fd);
        if(r!=1 || !FD_ISSET(fd,&set)) goto fail;
        out->value=r; return 0;
    }
    if(!strcmp(name,"eventfd2") || !strcmp(name,"eventfd")) { r=!strcmp(name,"eventfd2")?syscall(nr,0,EFD_CLOEXEC|EFD_NONBLOCK):syscall(nr,0); if(r<0) goto fail; uint64_t v=3,w=0; if(syscall(SYS_write,(int)r,&v,sizeof(v))!=(long)sizeof(v) || syscall(SYS_read,(int)r,&w,sizeof(w))!=(long)sizeof(w) || w!=v) { syscall(SYS_close,(int)r); goto fail; } syscall(SYS_close,(int)r); out->value=1; return 0; }
    if(!strcmp(name,"memfd_create")) { r=syscall(nr,"linux-abi-probe",MFD_CLOEXEC); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"epoll_create")) { r=syscall(nr,1); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"timerfd_create")) { r=syscall(nr,CLOCK_MONOTONIC,TFD_CLOEXEC|TFD_NONBLOCK); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"timerfd_gettime") || !strcmp(name,"timerfd_settime")) {
        int fd=(int)syscall(SYS_timerfd_create,CLOCK_MONOTONIC,TFD_CLOEXEC|TFD_NONBLOCK); if(fd<0) goto fail; struct itimerspec it;
        if(!strcmp(name,"timerfd_gettime")) { r=syscall(nr,fd,&it); if(r==0 && (it.it_value.tv_nsec<0 || it.it_value.tv_nsec>=1000000000L)) r=-1; }
        else { memset(&it,0,sizeof(it)); r=syscall(nr,fd,0,&it,NULL); }
        syscall(SYS_close,fd); if(r!=0) goto fail; out->value=r; return 0;
    }
    if(!strcmp(name,"pidfd_open")) { r=syscall(nr,getpid(),0); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"inotify_init1")) { r=syscall(nr,IN_CLOEXEC|IN_NONBLOCK); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"inotify_init")) { r=syscall(nr); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"inotify_add_watch")||!strcmp(name,"inotify_rm_watch")) { int fd=(int)syscall(SYS_inotify_init1,IN_CLOEXEC|IN_NONBLOCK); if(fd<0) goto fail; int wd=(int)syscall(SYS_inotify_add_watch,fd,temp_probe_path,IN_MODIFY); r=wd<0?-1:!strcmp(name,"inotify_add_watch")?wd:syscall(nr,fd,wd); if(!strcmp(name,"inotify_add_watch")&&wd>=0) syscall(SYS_inotify_rm_watch,fd,wd); syscall(SYS_close,fd); if(r<0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"sched_getaffinity")) { cpu_set_t set; CPU_ZERO(&set); r=syscall(nr,0,sizeof(set),&set); if(r<=0 || !CPU_COUNT(&set)) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"timer_create")||!strcmp(name,"timer_gettime")||!strcmp(name,"timer_settime")||!strcmp(name,"timer_getoverrun")||!strcmp(name,"timer_delete")) { r=test_timer_syscall(name,nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"setxattr")||!strcmp(name,"lsetxattr")||!strcmp(name,"fsetxattr")||!strcmp(name,"getxattr")||!strcmp(name,"lgetxattr")||!strcmp(name,"fgetxattr")||!strcmp(name,"listxattr")||!strcmp(name,"llistxattr")||!strcmp(name,"flistxattr")||!strcmp(name,"removexattr")||!strcmp(name,"lremovexattr")||!strcmp(name,"fremovexattr")) { r=test_xattr_syscall(name,nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"removexattrat")) { r=test_removexattrat_syscall(nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"fallocate")||!strcmp(name,"fadvise64")||!strcmp(name,"readahead")||!strcmp(name,"sync_file_range")||!strcmp(name,"copy_file_range")) { r=test_advanced_file_syscall(name,nr); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"sched_getparam")) { struct sched_param p; r=syscall(nr,0,&p); if(r!=0||p.sched_priority<0) goto fail; out->value=p.sched_priority; return 0; }
    if(!strcmp(name,"sched_getattr")||!strcmp(name,"sched_setattr")) { struct sched_attr attr; memset(&attr,0,sizeof(attr)); attr.size=sizeof(attr); if(!strcmp(name,"sched_setattr")) { if(syscall(SYS_sched_getattr,0,&attr,sizeof(attr),0)!=0) goto fail; r=syscall(nr,0,&attr,0); if(r!=0) goto fail; out->value=r; return 0; } r=syscall(nr,0,&attr,sizeof(attr),0); if(r!=0||attr.size<sizeof(attr)) goto fail; out->value=attr.sched_policy; return 0; }
    if(!strcmp(name,"sched_getscheduler")) { r=syscall(nr,0); if(r<0||r>SCHED_DEADLINE) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"sched_get_priority_max")||!strcmp(name,"sched_get_priority_min")) { r=syscall(nr,SCHED_OTHER); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"sched_rr_get_interval")) { struct timespec ts; r=syscall(nr,0,&ts); if(r!=0||ts.tv_sec<0||ts.tv_nsec<0||ts.tv_nsec>=1000000000L) goto fail; out->value=ts.tv_nsec; return 0; }
    if(!strcmp(name,"setpriority")) { int nice=getpriority(PRIO_PROCESS,0); r=syscall(nr,PRIO_PROCESS,0,nice); if(r!=0||getpriority(PRIO_PROCESS,0)!=nice) goto fail; out->value=nice; return 0; }
    if(!strcmp(name,"ioprio_get")) { r=syscall(nr,1,0); if(r<0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"get_mempolicy")) { int mode=0; unsigned long mask=0; r=syscall(nr,&mode,&mask,sizeof(mask)*8,NULL,0); if(r!=0) goto fail; out->value=mode; return 0; }
    if(!strcmp(name,"set_mempolicy")) { int mode=0; unsigned long mask[16]={0}; r=syscall(SYS_get_mempolicy,&mode,mask,sizeof(mask)*8,NULL,0); if(r!=0) goto fail; r=syscall(nr,mode,mask,sizeof(mask)*8); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"set_mempolicy_home_node")) { void *p=(void *)syscall(SYS_mmap,NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); if(p==MAP_FAILED) goto fail; *(volatile char *)p=1; unsigned cpu=0,node=0; if(syscall(SYS_getcpu,&cpu,&node,NULL)!=0) { syscall(SYS_munmap,p,4096); goto fail; } r=syscall(nr,(unsigned long)p,(unsigned long)p+4096,(unsigned long)node,0); int e=errno; syscall(SYS_munmap,p,4096); if(r!=0) { if(e==ENOENT||e==EPERM||e==EACCES) { out->status=3; out->error=e; return 3; } errno=e; goto fail; } out->value=r; return 0; }
    if(!strcmp(name,"syncfs")) { int fd=(int)syscall(SYS_openat,AT_FDCWD,temp_probe_path,O_RDONLY|O_CLOEXEC,0); if(fd<0) goto fail; r=syscall(nr,fd); syscall(SYS_close,fd); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"bpf")) { union bpf_attr attr; memset(&attr,0,sizeof(attr)); attr.map_type=BPF_MAP_TYPE_ARRAY; attr.key_size=sizeof(uint32_t); attr.value_size=sizeof(uint64_t); attr.max_entries=1; r=syscall(nr,BPF_MAP_CREATE,&attr,sizeof(attr)); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"pidfd_send_signal")) { int fd=(int)syscall(SYS_pidfd_open,getpid(),0); if(fd<0) goto fail; r=syscall(nr,fd,0,NULL,0); syscall(SYS_close,fd); if(r!=0) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"process_vm_readv")||!strcmp(name,"process_vm_writev")) { char data[]="self-vm"; struct iovec local={.iov_base=data,.iov_len=sizeof(data)},remote={.iov_base=data,.iov_len=sizeof(data)}; r=syscall(nr,getpid(),&local,1,&remote,1,0); if(r!=(long)sizeof(data)||strcmp(data,"self-vm")) goto fail; out->value=r; return 0; }
    if(!strcmp(name,"pidfd_getfd")) { int target=(int)syscall(SYS_openat,AT_FDCWD,"/dev/null",O_RDONLY|O_CLOEXEC,0); int pidfd=(int)syscall(SYS_pidfd_open,getpid(),0); if(target<0||pidfd<0) goto fail; r=syscall(nr,pidfd,target,0); syscall(SYS_close,target); syscall(SYS_close,pidfd); if(r<0) goto fail; syscall(SYS_close,(int)r); out->value=r; return 0; }
    if(!strcmp(name,"process_mrelease")) { pid_t child=fork(); if(child<0) goto fail; if(child==0) { void *p=malloc(1<<20); if(p) memset(p,1,1<<20); _exit(0); } int status=0; if(waitid(P_PID,child,NULL,WEXITED|WNOWAIT)!=0) goto fail; int pidfd=(int)syscall(SYS_pidfd_open,child,0); if(pidfd<0) { waitpid(child,NULL,0); goto fail; } r=syscall(nr,pidfd,0); int e=errno; syscall(SYS_close,pidfd); waitpid(child,&status,0); if(r!=0) { if(e==ESRCH) { out->status=3; out->error=e; return 3; } errno=e; goto fail; } out->value=r; return 0; }
    if(!strcmp(name,"wait4")||!strcmp(name,"waitid")) { pid_t child=fork(); if(child<0) goto fail; if(child==0) _exit(23); if(!strcmp(name,"wait4")) { int status=0; r=syscall(nr,child,&status,0,NULL); if(r!=child||!WIFEXITED(status)||WEXITSTATUS(status)!=23) goto fail; } else { siginfo_t info; memset(&info,0,sizeof(info)); r=syscall(nr,P_PID,child,&info,WEXITED,NULL); if(r!=0||info.si_pid!=child||info.si_status!=23) goto fail; } out->value=child; return 0; }
    out->status=2; out->error=0; return 2;
fail:
    out->error=errno;
    out->status=(errno==EOPNOTSUPP||errno==ENOTSUP||errno==ENODEV)?3:1;
    return out->status;
}

static const char *probe_syscall(const char *name, long nr, int *err_out, long *value_out,
                                 char *detail_out, size_t detail_size) {
    int fds[2];
    if(pipe(fds)<0) { if(err_out) *err_out=errno; return "probe_error"; }
    pid_t pid=fork();
    if(pid<0) { int e=errno; close(fds[0]); close(fds[1]); if(err_out) *err_out=e; return "probe_error"; }
    if(pid==0) {
        close(fds[0]);
        struct probe_result result={0};
        probe_detail[0]=0;
        (void)test_syscall(name,nr,&result);
        snprintf(result.detail,sizeof(result.detail),"%s",probe_detail);
        (void)write(fds[1],&result,sizeof(result));
        _exit(0);
    }
    close(fds[1]);
    struct probe_result result={0};
    struct pollfd pfd={.fd=fds[0],.events=POLLIN};
    int ready=poll(&pfd,1,1000);
    if(ready==0) { kill(pid,SIGKILL); waitpid(pid,NULL,0); close(fds[0]); if(err_out) *err_out=ETIMEDOUT; return "timed_out"; }
    ssize_t got=ready>0?read(fds[0],&result,sizeof(result)):-1;
    close(fds[0]);
    int status=0; waitpid(pid,&status,0);
    if(got!=(ssize_t)sizeof(result) || !WIFEXITED(status)) { if(err_out) *err_out=ECHILD; return "probe_error"; }
    if(err_out) *err_out=result.error;
    if(value_out) *value_out=result.value;
    if(detail_out && detail_size) snprintf(detail_out,detail_size,"%s",result.detail);
    if(result.status==0) return "passed";
    if(result.status==1) return result.error==ENOSYS?"unsupported_or_filtered":(result.error==EPERM||result.error==EACCES)?"blocked_by_policy":"failed";
    if(result.status==3) return "unsupported_by_environment";
    return "not_tested_no_safe_case";
}

static int namespace_probe(const char *name, int *err_out) {
    static const int flags[]={CLONE_NEWCGROUP,CLONE_NEWIPC,CLONE_NEWNS,CLONE_NEWNET,CLONE_NEWPID,CLONE_NEWTIME,CLONE_NEWUSER,CLONE_NEWUTS};
    static const char *names[]={"cgroup","ipc","mnt","net","pid","time","user","uts"};
    int flag=0;
    for(size_t i=0;i<sizeof(names)/sizeof(names[0]);++i) if(!strcmp(name,names[i])) flag=flags[i];
    if(!flag) { if(err_out) *err_out=EINVAL; return -1; }
    pid_t pid=fork();
    if(pid<0) { if(err_out) *err_out=errno; return -1; }
    if(pid==0) {
        if(unshare(flag)==0) _exit(0);
        int e=errno;
        _exit(e==EINVAL?2:(e==ENOSYS?3:(e==EPERM||e==EACCES?4:5)));
    }
    int st=0; waitpid(pid,&st,0);
    if(!WIFEXITED(st)) { if(err_out) *err_out=ECHILD; return -1; }
    int code=WEXITSTATUS(st);
    if(code==0) { if(err_out) *err_out=0; return 1; }
    if(code==2) { if(err_out) *err_out=EINVAL; return 0; }
    if(code==3) { if(err_out) *err_out=ENOSYS; return 0; }
    if(code==4) { if(err_out) *err_out=EPERM; return 0; }
    if(err_out) *err_out=EIO;
    return -1;
}

static void json_string(const char *s) {
    putchar('"');
    for (; *s; ++s) { unsigned char c=(unsigned char)*s; if (c=='"'||c=='\\') { putchar('\\'); putchar(c); } else if (c<32) printf("\\u%04x", c); else putchar(c); }
    putchar('"');
}

static void print_ns(const char *name, int json, int *first) {
    char path[PATH_MAX], val[256];
    snprintf(path, sizeof(path), "/proc/self/ns/%s", name);
    ssize_t n=readlink(path, val, sizeof(val)-1);
    if (n<0) snprintf(val,sizeof(val),"unavailable:%s",strerror(errno)); else val[n]=0;
    int e=0, supported=namespace_probe(name,&e);
    const char *state=supported==1?"unshare_allowed":e==EPERM?"present_but_blocked":e==ENOSYS?"unavailable_or_filtered":e==EINVAL?"unsupported_by_kernel_or_config":"probe_error";
    if (json) { if (!*first) putchar(','); *first=0; json_string(name); printf(":{\"id\":"); json_string(val); printf(",\"probe\":"); json_string(state); printf(",\"errno\":%d}",e); }
    else printf("  %-12s %-28s probe=%s%s%s\n", name, val, state, e?" errno=":"", e?strerror(e):"");
}

static void print_value(const char *label, const char *value, int json, int *first) {
    if (json) { if (!*first) putchar(','); *first=0; json_string(label); putchar(':'); json_string(value); }
    else printf("%-25s %s\n", label, value);
}

static void print_cgroup_features(int json, const char *membership) {
    static const char *files[]={"cgroup.procs","cgroup.threads","cgroup.events","cgroup.freeze","cgroup.kill","cpu.max","cpuset.cpus.effective","io.max","memory.max","memory.events","pids.max"};
    char base[PATH_MAX]="/sys/fs/cgroup";
    if(membership && !strncmp(membership,"0::",3)) {
        const char *relative=membership+3;
        if(*relative=='/') ++relative;
        if(*relative) snprintf(base,sizeof(base),"/sys/fs/cgroup/%s",relative);
    }
    if(json) { printf(",\"feature_scope\":"); json_string(base); }
    else printf("feature_scope: %s\n",base);
    if(json) printf(",\"features\":{");
    else puts("cgroup_interfaces:");
    int first=1;
    for(size_t i=0;i<sizeof(files)/sizeof(files[0]);++i) {
        char path[PATH_MAX]; snprintf(path,sizeof(path),"%s/%s",base,files[i]);
        int visible=access(path,F_OK)==0, readable=visible&&access(path,R_OK)==0, writable=visible&&access(path,W_OK)==0;
        if(json) {
            if(!first) putchar(',');
            first=0;
            json_string(files[i]); printf(":{\"visible\":%s,\"readable\":%s,\"writable\":%s}",visible?"true":"false",readable?"true":"false",writable?"true":"false");
        } else printf("  %-24s visible=%s readable=%s writable=%s\n",files[i],visible?"yes":"no",readable?"yes":"no",writable?"yes":"no");
    }
    if(json) putchar('}');
}

static int probe_tmp_file(char *detail, size_t size) {
    char path[]="/tmp/linux-abi-probe-XXXXXX";
    int seed=mkstemp(path);
    if(seed<0) { snprintf(detail,size,"mkstemp:%s",strerror(errno)); return -1; }
    close(seed);
    unlink(path);
    long fd=syscall(SYS_openat,AT_FDCWD,path,O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC,0600);
    if(fd<0) { snprintf(detail,size,"openat:%s",strerror(errno)); return -1; }
    const char expected[]="linux-abi-probe";
    long written=syscall(SYS_write,fd,expected,sizeof(expected));
    long pos=syscall(SYS_lseek,fd,0,SEEK_SET);
    char actual[sizeof(expected)]; memset(actual,0,sizeof(actual));
    long got=syscall(SYS_read,fd,actual,sizeof(actual));
    struct stat st; long stat_result=syscall(SYS_fstat,fd,&st);
    int saved=errno;
    (void)syscall(SYS_close,fd);
    long removed=syscall(SYS_unlinkat,AT_FDCWD,path,0);
    if(written!=(long)sizeof(expected) || pos!=0 || got!=(long)sizeof(expected) || memcmp(expected,actual,sizeof(expected)) || stat_result<0 || removed<0) {
        snprintf(detail,size,"write=%ld seek=%ld read=%ld stat=%ld unlink=%ld errno=%s",written,pos,got,stat_result,removed,strerror(saved));
        unlink(path); return -1;
    }
    snprintf(detail,size,"openat/write/read/lseek/fstat/close/unlinkat passed in /tmp");
    return 0;
}

static int write_summary_file(const char *path,const struct utsname *u,size_t total,size_t passed,size_t failed,size_t blocked,size_t unavailable,size_t not_tested,const char *controllers,const char *membership,const char *cgfs,int tmp_ok) {
    FILE *f=fopen(path,"w");
    if(!f) return -1;
    double percent=total?100.0*(double)passed/(double)total:0.0;
    fprintf(f,"# Linux ABI 检测总结\n\n");
    fprintf(f,"- 内核：`%s`\n- 架构：`%s`，%zu 位用户态\n",u->release,arch_name(),sizeof(void*)*8);
    fprintf(f,"- syscall 通过率：**%zu/%zu (%.1f%%)**\n",passed,total,percent);
    fprintf(f,"- 通过：%zu；失败：%zu；策略阻止：%zu；内核/文件系统不可用：%zu；未测试：%zu\n\n",passed,failed,blocked,unavailable,not_tested);
    fprintf(f,"## Namespace\n\n| 类型 | 当前 namespace | 创建探测 | errno |\n|---|---|---|---:|\n");
    const char *nss[]={"cgroup","ipc","mnt","net","pid","time","user","uts"};
    for(size_t i=0;i<sizeof(nss)/sizeof(nss[0]);++i) {
        char p[PATH_MAX],id[256]="unavailable"; snprintf(p,sizeof(p),"/proc/self/ns/%s",nss[i]);
        ssize_t n=readlink(p,id,sizeof(id)-1); if(n>=0) id[n]=0;
        int e=0,ok=namespace_probe(nss[i],&e);
        const char *state=ok==1?"allowed":e==EPERM||e==EACCES?"blocked":e==EINVAL||e==ENOSYS?"unsupported/filtered":"error";
        fprintf(f,"| %s | `%s` | %s | %d |\n",nss[i],id,state,e);
    }
    fprintf(f,"\n## Cgroup\n\n- 文件系统：`%s`\n- 控制器：`%s`\n- 当前进程成员路径：`%s`\n- `/tmp` 文件 syscall 测试：%s\n\n",cgfs,controllers?controllers:"unavailable",membership?membership:"unavailable",tmp_ok==0?"通过":"失败");
    fprintf(f,"## 口径\n\n通过率分母是固定清单或本机架构头文件枚举后、所选测试范围内的唯一 syscall 编号总数。只有使用 syscall 专用参数且返回值/结果校验通过的项目计入通过；策略拒绝与未测试项目仍计入分母。这是所选测试的通过率，不是完整 Linux 兼容百分比。跨系统比较须使用同一 ELF、同一清单、同一选项和相同文件系统。\n");
    int result=fclose(f);
    return result==0?0:-1;
}

int main(int argc, char **argv) {
    int json=0,fs_only=0,strict=0;
    const char *table_path=NULL,*export_path=NULL,*summary_path="linux_abi_summary.md";
    for(int i=1;i<argc;++i) {
        if(!strcmp(argv[i],"--json") || !strcmp(argv[i],"-j")) json=1;
        else if(!strcmp(argv[i],"--fs")) fs_only=1;
        else if(!strcmp(argv[i],"--strict")) strict=1;
        else if(!strcmp(argv[i],"--syscalls") && i+1<argc) table_path=argv[++i];
        else if(!strcmp(argv[i],"--export-syscalls") && i+1<argc) export_path=argv[++i];
        else if(!strcmp(argv[i],"--summary") && i+1<argc) summary_path=argv[++i];
        else {
            fprintf(stderr,"Usage: %s [--json] [--fs] [--strict] [--syscalls FILE] [--export-syscalls FILE] [--summary FILE]\n",argv[0]);
            return !strcmp(argv[i],"--help") ? 0 : 2;
        }
    }
    struct utsname u; memset(&u,0,sizeof(u)); uname(&u);
    struct list calls={0};
    if ((table_path ? load_syscalls(&calls,table_path) : collect_syscalls(&calls))<0) {
        fprintf(stderr,"Unable to load syscall list: supply a valid table with matching architecture/bits via --syscalls, or install compiler headers and cc.\n");
        free_syscalls(&calls);
        return 1;
    }
    if(fs_only) filter_filesystem_syscalls(&calls);
    if(!calls.n) { fprintf(stderr,"No syscalls in selected scope.\n"); free_syscalls(&calls); return 1; }
    if(export_path) {
        int result=export_syscalls(&calls,export_path);
        free_syscalls(&calls);
        return result==0 ? 0 : 1;
    }
    snprintf(temp_probe_path,sizeof(temp_probe_path),"/tmp/linux-abi-call-XXXXXX");
    int seed_fd=mkstemp(temp_probe_path);
    if(seed_fd<0) { fprintf(stderr,"Unable to create /tmp syscall fixture: %s\n",strerror(errno)); return 1; }
    close(seed_fd);
    int first=1;
    if (json) printf("{\"system\":{");
    print_value("kernel",u.release,json,&first);
    print_value("architecture",arch_name(),json,&first);
    char bits[16]; snprintf(bits,sizeof(bits),"%zu",sizeof(void*)*8);
    print_value("userspace_bits",bits,json,&first);
    if (json) { printf("},\"namespaces\":{"); first=1; } else { puts("\nNamespaces (current process):"); first=1; }
    const char *nss[]={"cgroup","ipc","mnt","net","pid","time","user","uts"};
    for(size_t i=0;i<sizeof(nss)/sizeof(nss[0]);++i) print_ns(nss[i],json,&first);
    char *cg=read_file("/sys/fs/cgroup/cgroup.controllers");
    char *sub=read_file("/proc/self/cgroup");
    if(json) printf("},\"cgroup\":{"); else puts("\nCgroup:");
    first=1;
    print_value("version", access("/sys/fs/cgroup/cgroup.controllers",R_OK)==0?"v2 or hybrid":"v1 or unavailable",json,&first);
    print_value("controllers",cg?cg:"unavailable",json,&first);
    print_value("process_membership",sub?sub:"unavailable",json,&first);
    struct stat cgstat; int cg_mounted=stat("/sys/fs/cgroup",&cgstat)==0 && S_ISDIR(cgstat.st_mode);
    print_value("filesystem_visible",cg_mounted?"yes":"no",json,&first);
    print_value("v2_controller_file",access("/sys/fs/cgroup/cgroup.controllers",R_OK)==0?"readable":"not readable",json,&first);
    struct statfs cgf; const char *cgfs="unknown";
    if(statfs("/sys/fs/cgroup",&cgf)==0) {
#ifdef CGROUP2_SUPER_MAGIC
        if((unsigned long)cgf.f_type==(unsigned long)CGROUP2_SUPER_MAGIC) cgfs="cgroup2";
        else
#endif
#ifdef CGROUP_SUPER_MAGIC
        if((unsigned long)cgf.f_type==(unsigned long)CGROUP_SUPER_MAGIC) cgfs="cgroup v1";
        else
#endif
        cgfs="other filesystem";
    }
    print_value("filesystem_type",cgfs,json,&first);
    char tmp_detail[256]; int tmp_ok=probe_tmp_file(tmp_detail,sizeof(tmp_detail));
    if(json) { if(!first) putchar(','); first=0; json_string("tmp_file_probe"); printf(":{\"status\":"); json_string(tmp_ok==0?"passed":"failed"); printf(",\"detail\":"); json_string(tmp_detail); putchar('}'); }
    else printf("%-25s %s: %s\n","tmp_file_probe",tmp_ok==0?"passed":"failed",tmp_detail);
    print_cgroup_features(json,sub);
    size_t unique_calls=0;
    for(size_t i=0;i<calls.n;++i) if(!seen(&calls,calls.v[i].nr,i)) ++unique_calls;
    if(json) {
        printf("},\"syscalls\":{\"source\":\"syscall-specific arguments with return-value validation; unsupported safe cases are explicitly untested\",\"list_source\":");
        json_string(table_path ? table_path : "local compiler headers");
        printf(",\"scope\":\"%s\",\"count\":%zu,\"entries\":[",fs_only ? "filesystem" : "all",unique_calls);
    }
    else printf("\nSyscall runtime probes (%zu unique numbers; syscall-specific arguments and return checks):\n",unique_calls);
    int first_call=1; size_t passed=0, failed=0, blocked=0, unavailable=0, not_tested=0;
    for(size_t i=0;i<calls.n;++i) {
        if(seen(&calls,calls.v[i].nr,i)) continue;
        int e=0; long value=0; char detail[160]={0};
        const char *state=probe_syscall(calls.v[i].name,calls.v[i].nr,&e,&value,detail,sizeof(detail));
        if(!strcmp(state,"passed")) ++passed;
        else if(!strcmp(state,"blocked_by_policy")) ++blocked;
        else if(!strcmp(state,"unsupported_by_environment")||!strcmp(state,"unsupported_or_filtered")) ++unavailable;
        else if(!strncmp(state,"not_tested",10)) ++not_tested;
        else ++failed;
        if(json) { if(!first_call) putchar(','); first_call=0; printf("{\"name\":"); json_string(calls.v[i].name); printf(",\"number\":%ld,\"probe\":",calls.v[i].nr); json_string(state); printf(",\"return_checked\":%s,\"return_value\":%ld,\"errno\":%d,\"detail\":",!strcmp(state,"passed")?"true":"false",value,e); json_string(detail); putchar('}'); }
        else printf("  %-32s %-26s return=%ld errno=%d%s%s%s%s\n",calls.v[i].name,state,value,e,e?" ":"",e?strerror(e):"",detail[0]?" detail=":"",detail);
    }
    int summary_ok=write_summary_file(summary_path,&u,unique_calls,passed,failed,blocked,unavailable,not_tested,cg,sub,cgfs,tmp_ok);
    double pass_percent=unique_calls?100.0*(double)passed/(double)unique_calls:0.0;
    if(json) { printf("],\"summary\":{\"passed\":%zu,\"failed\":%zu,\"blocked_by_policy\":%zu,\"unsupported_or_filtered\":%zu,\"not_tested\":%zu,\"pass_rate\":\"%zu/%zu\",\"pass_rate_percent\":%.1f,\"report_file\":",passed,failed,blocked,unavailable,not_tested,passed,unique_calls,pass_percent); json_string(summary_path); printf(",\"report_written\":%s}}}\n",summary_ok==0?"true":"false"); }
    else printf("\nSummary: pass_rate=%zu/%zu (%.1f%%) passed=%zu failed=%zu blocked_by_policy=%zu unsupported_or_filtered=%zu not_tested=%zu\nSummary file: %s (%s)\n",passed,unique_calls,pass_percent,passed,failed,blocked,unavailable,not_tested,summary_path,summary_ok==0?"written":"write failed");
    unlink(temp_probe_path);
    free_syscalls(&calls); free(cg); free(sub);
    return strict && (passed!=unique_calls || tmp_ok || summary_ok) ? 1 : 0;
}
