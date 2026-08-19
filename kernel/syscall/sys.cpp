#include <syscall/syscall.h>
#include <proto.hpp>
#include <fs/vfs/vfs.h>
#include <fs/fatfs/fatfs.h>
#include <fs/vfs/anonfs.h>
#include <ioctl.h>
#include <cpu/fsgsbase.h>
#include <task/poll.h>
#include <mm/lazyalloc.h>
#include <mm/frame.h>
#include <mm/uaccess.h>
#include <mm/hhdm.h>
#include "../build_settings.h"
#include <net/socket.h>
#include <net/unixsock.h>
#include <pipe.h>
#include <rtc.h>
#include <tty.h>
#include <vt.h>
#include <input/evdev.h>
#include <task/ipc.h>
#include <task/scheduler.h>
#include <mutex.h>
#include <math.hpp>
#include <user/user.h>

extern lock_queue *pcb_group_queue;

static constexpr size_t USER_IO_BOUNCE_BYTES = 0x10000UL;
static constexpr size_t USER_PATH_MAX        = 4096UL;
static constexpr size_t USER_IOV_MAX         = 1024UL;
static constexpr size_t USER_POLL_MAX        = FD_SETSIZE;
static constexpr size_t SOCKET_ADDR_MIN      = sizeof(sa_family_t);
static constexpr size_t SOCKET_ADDR_MAX      = sizeof(struct sockaddr_un) > sizeof(struct sockaddr_in6)
                                                   ? sizeof(struct sockaddr_un)
                                                   : sizeof(struct sockaddr_in6);
static constexpr uint64_t CLONE_THREAD_FLAG  = 0x00010000ULL;
static constexpr uint64_t CLONE_PIDFD_FLAG   = 0x00001000ULL;
static constexpr uint64_t SLOW_PATH_SYSCALL_NS = 200000000ULL;

static void epoll_close_node(vfs_node_t node);
static const char *trace_task_name();
static bool task_shm_trace_enabled();
static bool path_shm_trace_enabled(const char *path);
static bool fd_shm_trace_enabled(fd_file_handle *handle);

static anonfs_memfd_t *sys_fd_memfd(fd_file_handle *handle)
{
    if (handle == NULL || handle->node == NULL || handle->node->handle == NULL) return NULL;
    if ((handle->node->type & file_anon) == 0) return NULL;

    anonfs_handle_t *anon = (anonfs_handle_t *)handle->node->handle;
    if (anon->kind != ANONFS_MEMFD) return NULL;
    return &anon->u.memfd;
}

static bool sys_fd_uses_offset(fd_file_handle *handle)
{
    if (handle == NULL || handle->node == NULL) return false;
    if (handle->node->type & (file_pipe | file_socket)) return false;

    // eventfd/timerfd/signalfd/inotify are stream-like anon fds; memfd is the seekable anon object.
    if (handle->node->type & file_anon) return sys_fd_memfd(handle) != NULL;

    return handle->node->size != (uint64_t)-1;
}

static bool sys_memfd_resize_sealed(anonfs_memfd_t *memfd, uint64_t new_size, uint64_t *old_size_out)
{
    if (memfd == NULL) return false;

    spin_lock(&memfd->lock);
    uint64_t old_size = memfd->size;
    uint32_t seals = memfd->seals;
    spin_unlock(&memfd->lock);

    if (old_size_out != NULL) *old_size_out = old_size;
    return (new_size < old_size && (seals & F_SEAL_SHRINK)) || (new_size > old_size && (seals & F_SEAL_GROW));
}

static void print_kernel_duration(uint64_t ns)
{
    write_serial_fmt("%llu.%03llums",
                     (unsigned long long)(ns / 1000000ULL),
                     (unsigned long long)((ns / 1000ULL) % 1000ULL));
}

static void trace_slow_path_syscall(const char *syscall, int dirfd, const char *path, uint64_t flags,
                                    int64_t ret, uint64_t elapsed_ns)
{
#if !CONFIG_KERNEL_PROFILER
    (void)syscall;
    (void)dirfd;
    (void)path;
    (void)flags;
    (void)ret;
    (void)elapsed_ns;
#else
    if (elapsed_ns < SLOW_PATH_SYSCALL_NS) return;

    tcb_t task = get_current_task();
    pcb_t proc = task != NULL ? task->parent_group : NULL;
    write_serial_fmt("[prof] slow path syscall=%s task=%s pid=%llu dirfd=%d flags=0x%llx ret=%lld dur=",
                     syscall != NULL ? syscall : "?",
                     task != NULL ? task->name : "?",
                     (unsigned long long)(proc != NULL ? proc->pid : 0),
                     dirfd,
                     (unsigned long long)flags,
                     (long long)ret);
    print_kernel_duration(elapsed_ns);
    write_serial_fmt(" path=%s\n", path != NULL ? path : "(null)");
#endif
}

static void trace_slow_mmap_syscall(uint64_t addr, size_t length, uint64_t prot, uint64_t flags, int fd,
                                    uint64_t offset, fd_file_handle *handle, uint64_t ret, uint64_t elapsed_ns)
{
#if !CONFIG_KERNEL_PROFILER
    (void)addr;
    (void)length;
    (void)prot;
    (void)flags;
    (void)fd;
    (void)offset;
    (void)handle;
    (void)ret;
    (void)elapsed_ns;
#else
    if (elapsed_ns < SLOW_PATH_SYSCALL_NS) return;

    char *path = handle != NULL && handle->node != NULL ? vfs_get_fullpath(handle->node) : NULL;
    tcb_t task = get_current_task();
    pcb_t proc = task != NULL ? task->parent_group : NULL;
    write_serial_fmt("[prof] slow mmap task=%s pid=%llu addr=0x%llx len=%llu prot=0x%llx flags=0x%llx fd=%d off=%llu ret=0x%llx dur=",
                     task != NULL ? task->name : "?",
                     (unsigned long long)(proc != NULL ? proc->pid : 0),
                     (unsigned long long)addr,
                     (unsigned long long)length,
                     (unsigned long long)prot,
                     (unsigned long long)flags,
                     fd,
                     (unsigned long long)offset,
                     (unsigned long long)ret);
    print_kernel_duration(elapsed_ns);
    write_serial_fmt(" path=%s\n", path != NULL ? path : "(anonymous)");
    free(path);
#endif
}

struct futex_waiter
{
    uint32_t *uaddr;
    page_directory_t *pagedir;
    uint32_t bitset;
    tcb_t task;
    futex_waiter *next;
};

static spin_t futex_wait_lock = SPIN_INIT;
static futex_waiter *futex_waiters = NULL;

static bool checked_add_size(size_t a, size_t b, size_t *out)
{
    if (out == NULL) return false;
    if (a > (size_t)-1 - b) return false;
    *out = a + b;
    return true;
}

static bool checked_mul_size(size_t a, size_t b, size_t *out)
{
    if (out == NULL) return false;
    if (a != 0 && b > (size_t)-1 / a) return false;
    *out = a * b;
    return true;
}

static bool checked_timespec_to_ns(const struct timespec *ts, uint64_t *out)
{
    if (ts == NULL || out == NULL) return false;
    if (ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000L) return false;
    if ((uint64_t)ts->tv_sec > UINT64_MAX / 1000000000ULL) return false;
    uint64_t sec_ns = (uint64_t)ts->tv_sec * 1000000000ULL;
    if (sec_ns > UINT64_MAX - (uint64_t)ts->tv_nsec) return false;
    *out = sec_ns + (uint64_t)ts->tv_nsec;
    return true;
}

static uint64_t poll_empty_wait_ns(uint64_t timeout_ns, bool infinite)
{
    if (timeout_ns == 0 && !infinite) return 0;

    uint64_t start_time = nanoTime();
    while (infinite || nanoTime() - start_time < timeout_ns)
    {
        if (signals_pending_quick(get_current_task())) return (uint64_t)-EINTR;
        uint64_t sleep_ns = 100000000ULL;
        if (!infinite)
        {
            uint64_t elapsed = nanoTime() - start_time;
            if (elapsed >= timeout_ns) break;
            uint64_t remaining = timeout_ns - elapsed;
            if (remaining < sleep_ns) sleep_ns = remaining;
        }
        scheduler_sleep_ns(sleep_ns);
    }

    return 0;
}

static void poll_wait_slice(uint64_t start_time, uint64_t timeout_ns, bool infinite, uint64_t *seen_generation)
{
    uint64_t sleep_ns = 10000000ULL;
    if (!infinite)
    {
        uint64_t elapsed = nanoTime() - start_time;
        if (elapsed >= timeout_ns) return;
        uint64_t remaining = timeout_ns - elapsed;
        if (remaining < sleep_ns) sleep_ns = remaining;
    }

    uint64_t expected_generation = seen_generation != NULL ? *seen_generation : poll_event_generation();
    poll_waiter_arm();
    poll_waiter_sleep(expected_generation, sleep_ns, seen_generation);
    poll_waiter_disarm();
}

static bool poll_timeout_ms_to_ns(int64_t timeout_ms, uint64_t *timeout_ns, bool *infinite_timeout)
{
    if (timeout_ns == NULL || infinite_timeout == NULL) return false;

    if (timeout_ms < 0)
    {
        *timeout_ns = 0;
        *infinite_timeout = true;
        return true;
    }

    if ((uint64_t)timeout_ms > UINT64_MAX / 1000000ULL) return false;
    *timeout_ns = (uint64_t)timeout_ms * 1000000ULL;
    *infinite_timeout = false;
    return true;
}

static bool align_up_u64(uint64_t value, uint64_t align, uint64_t *out)
{
    if (out == NULL || align == 0) return false;
    uint64_t addend = align - 1;
    if (value > UINT64_MAX - addend) return false;
    *out = (value + addend) & ~(align - 1);
    return true;
}

static bool add_u64_i64(uint64_t base, int64_t offset, uint64_t *out)
{
    if (out == NULL) return false;
    if (offset >= 0)
    {
        uint64_t addend = (uint64_t)offset;
        if (base > UINT64_MAX - addend) return false;
        *out = base + addend;
        return true;
    }

    uint64_t subtrahend = (uint64_t)(-(offset + 1)) + 1;
    if (base < subtrahend) return false;
    *out = base - subtrahend;
    return true;
}

static bool trace_xbps_wait_task()
{
#if !CONFIG_KERNEL_XBPS_WAIT_DEBUG
    return false;
#else
    tcb_t task = get_current_task();
    if (task == NULL || task->parent_group == NULL || !task->parent_group->linux_abi) return false;
    return strstr(task->name, "xbps") != NULL || strstr(task->parent_group->name, "xbps") != NULL;
#endif
}

static size_t bounded_strlen(const char *str, size_t max_len)
{
    if (str == NULL) return 0;
    size_t len = 0;
    while (len < max_len && str[len] != '\0')
        len++;
    return len;
}

static bool user_bitmap_bytes(uint64_t nfds, size_t *out)
{
    if (out == NULL) return false;
    if (nfds > FD_SETSIZE) return false;
    *out = ((size_t)nfds + 7) / 8;
    return true;
}

static bool user_word_accessible(page_directory_t *pagedir, const void *addr)
{
    if (pagedir == NULL || addr == NULL) return false;
    uint64_t uaddr = (uint64_t)(uintptr_t)addr;
    return !check_user_overflow(uaddr, sizeof(uint32_t)) && translate_address(pagedir, uaddr) != 0;
}

static int futex_read_user_word(page_directory_t *pagedir, uint32_t *uaddr, uint32_t *value)
{
    if (value == NULL) return -EINVAL;
    if (!user_word_accessible(pagedir, uaddr)) return -EFAULT;
    if (!copy_from_user_pagedir(pagedir, value, uaddr, sizeof(*value))) return -EFAULT;
    return 0;
}

static int futex_write_user_word(page_directory_t *pagedir, uint32_t *uaddr, uint32_t value)
{
    if (!user_word_accessible(pagedir, uaddr)) return -EFAULT;
    if (!copy_to_user_pagedir(pagedir, uaddr, &value, sizeof(value))) return -EFAULT;
    return 0;
}

static int futex_prepare_waiter(futex_waiter *waiter, uint32_t expected, uint64_t wakeup_time)
{
    if (waiter == NULL || waiter->task == NULL) return -EINVAL;

    spin_lock(&futex_wait_lock);
    uint32_t current = 0;
    int read_ret = futex_read_user_word(waiter->pagedir, waiter->uaddr, &current);
    if (read_ret < 0 || current != expected)
    {
        spin_unlock(&futex_wait_lock);
        return read_ret < 0 ? read_ret : -EAGAIN;
    }

    waiter->next = futex_waiters;
    futex_waiters = waiter;
    waiter->task->wakeup_time = wakeup_time;
    waiter->task->status = FUTEX;
    spin_unlock(&futex_wait_lock);
    return 0;
}

static bool futex_dequeue_waiter(futex_waiter *waiter)
{
    if (waiter == NULL) return false;

    bool removed = false;
    spin_lock(&futex_wait_lock);
    futex_waiter **link = &futex_waiters;
    while (*link != NULL)
    {
        if (*link == waiter)
        {
            *link = waiter->next;
            waiter->next = NULL;
            removed = true;
            break;
        }
        link = &(*link)->next;
    }
    spin_unlock(&futex_wait_lock);
    return removed;
}

void futex_cancel_task_waiters(tcb_t task)
{
    if (task == NULL) return;

    spin_lock(&futex_wait_lock);
    futex_waiter **link = &futex_waiters;
    while (*link != NULL)
    {
        futex_waiter *waiter = *link;
        if (waiter->task == task)
        {
            *link = waiter->next;
            waiter->next = NULL;
            continue;
        }
        link = &waiter->next;
    }
    spin_unlock(&futex_wait_lock);
}

int futex_wake_waiters(uint32_t *uaddr, page_directory_t *pagedir, int max_wake, uint32_t bitset)
{
    if (uaddr == NULL || pagedir == NULL || max_wake <= 0) return 0;

    int woken = 0;
    spin_lock(&futex_wait_lock);
    futex_waiter **link = &futex_waiters;
    while (*link != NULL && woken < max_wake)
    {
        futex_waiter *waiter = *link;
        if (waiter->uaddr == uaddr && waiter->pagedir == pagedir && (waiter->bitset & bitset) != 0)
        {
            *link = waiter->next;
            waiter->next = NULL;
            if (waiter->task != NULL && waiter->task->status == FUTEX)
            {
                scheduler_wake_task(waiter->task);
                woken++;
            }
            continue;
        }
        link = &waiter->next;
    }
    spin_unlock(&futex_wait_lock);
    return woken;
}

union socket_addr_storage
{
    struct sockaddr    base;
    struct sockaddr_in6 in6;
    struct sockaddr_un un;
    struct sockaddr_nl nl;
    uint8_t            bytes[SOCKET_ADDR_MAX];
};

static int64_t vfs_io_status(size_t status)
{
    if (status == (size_t)VFS_STATUS_FAILED) return -EIO;
    int64_t signed_status = (int64_t)status;
    return signed_status < 0 ? signed_status : (int64_t)status;
}

static void unix_msg_release_rights(fd_file_handle **handles, size_t fd_count);
static bool trace_ptyxis_task();

static struct ucred unix_msg_current_cred()
{
    tcb_t task = get_current_task();
    pcb_t process = task != NULL ? task->parent_group : NULL;
    struct ucred cred = {};
    cred.pid = process != NULL ? (int)process->pid : 0;
    cred.uid = process != NULL ? (int)process->uid : 0;
    cred.gid = process != NULL ? (int)process->gid : 0;
    return cred;
}

static bool unix_msg_cred_matches_current(const struct ucred *cred)
{
    if (cred == NULL) return false;
    struct ucred current = unix_msg_current_cred();
    return cred->pid == current.pid && cred->uid == current.uid && cred->gid == current.gid;
}

static fd_file_handle **unix_msg_copy_rights_from_user(page_directory_t *pagedir, const struct msghdr *kmsg,
                                                       size_t *out_fd_count, int *out_error,
                                                       struct ucred *out_cred, bool *out_has_cred)
{
    if (out_fd_count != NULL) *out_fd_count = 0;
    if (out_error != NULL) *out_error = 0;
    if (out_has_cred != NULL) *out_has_cred = false;
    if (out_cred != NULL) memset(out_cred, 0, sizeof(*out_cred));
    if (kmsg == NULL || kmsg->msg_controllen == 0 || kmsg->msg_control == NULL) {
        return NULL;
    }

    if (kmsg->msg_controllen > USER_IO_BOUNCE_BYTES) {
        if (out_error != NULL) *out_error = -EINVAL;
        return NULL;
    }

    uint8_t *control = (uint8_t *)malloc(kmsg->msg_controllen);
    if (control == NULL) {
        if (out_error != NULL) *out_error = -ENOMEM;
        return NULL;
    }
    if (!copy_from_user_pagedir(pagedir, control, kmsg->msg_control, kmsg->msg_controllen)) {
        free(control);
        if (out_error != NULL) *out_error = -EFAULT;
        return NULL;
    }

    struct msghdr control_msg = {};
    control_msg.msg_control = control;
    control_msg.msg_controllen = kmsg->msg_controllen;

    fd_file_handle **out_handles = NULL;
    size_t fd_count = 0;
    struct ucred parsed_cred = {};
    bool has_cred = false;
    int error = 0;
    for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&control_msg);
         cmsg != NULL;
         cmsg = CMSG_NXTHDR(&control_msg, cmsg))
    {
        if (cmsg->cmsg_len < CMSG_LEN(0)) {
            error = -EINVAL;
            goto fail;
        }
        if (cmsg->cmsg_level != SOL_SOCKET) continue;
        if (cmsg->cmsg_type == SCM_CREDENTIALS) {
            if (cmsg->cmsg_len < CMSG_LEN(sizeof(struct ucred)) || has_cred) {
                error = -EINVAL;
                goto fail;
            }
            memcpy(&parsed_cred, CMSG_DATA(cmsg), sizeof(parsed_cred));
            if (!unix_msg_cred_matches_current(&parsed_cred)) {
                error = -EPERM;
                goto fail;
            }
            has_cred = true;
            continue;
        }
        if (cmsg->cmsg_type != SCM_RIGHTS) {
            error = -EINVAL;
            goto fail;
        }
        if (out_handles != NULL) {
            error = -EINVAL;
            goto fail;
        }

        size_t payload_len = cmsg->cmsg_len - CMSG_LEN(0);
        if ((payload_len % sizeof(int)) != 0) {
            error = -EINVAL;
            goto fail;
        }
        /* Linux accepts an empty SCM_RIGHTS header as carrying no descriptors. */
        if (payload_len == 0) continue;

        fd_count = payload_len / sizeof(int);
        out_handles = (fd_file_handle **)calloc(fd_count, sizeof(fd_file_handle *));
        if (out_handles == NULL) {
            error = -ENOMEM;
            goto fail;
        }

        int *fds = (int *)CMSG_DATA(cmsg);
        for (size_t i = 0; i < fd_count; i++) {
            fd_file_handle *src = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fds[i]);
            if (src == NULL) {
                error = -EBADF;
                goto fail;
            }

            fd_file_handle *dup = fd_dup(src);
            if (dup == NULL) {
                error = -ENOMEM;
                goto fail;
            }
            dup->fd = (size_t)-1;
            out_handles[i] = dup;
            if (trace_ptyxis_task())
                write_serial_fmt("[DEBUG-ptyxis] scm-send fd=%d node=%p type=0x%x fsid=%u handle=%p ref=%u\n",
                                 fds[i], src->node, src->node != NULL ? src->node->type : 0,
                                 src->node != NULL ? src->node->fsid : 0,
                                 src->node != NULL ? src->node->handle : NULL,
                                 src->node != NULL ? src->node->refcount : 0);
        }
    }

    free(control);
    if (out_fd_count != NULL) *out_fd_count = fd_count;
    if (out_cred != NULL) *out_cred = parsed_cred;
    if (out_has_cred != NULL) *out_has_cred = has_cred;
    return out_handles;

fail:
    unix_msg_release_rights(out_handles, fd_count);
    free(control);
    if (out_error != NULL) *out_error = error;
    return NULL;
}

static void unix_msg_release_rights(fd_file_handle **handles, size_t fd_count)
{
    if (handles == NULL) return;
    for (size_t i = 0; i < fd_count; i++) {
        if (handles[i] == NULL) continue;
        vfs_close(handles[i]->node);
        free(handles[i]);
    }
    free(handles);
}

static int unix_msg_install_ancillary_to_user(page_directory_t *pagedir, struct msghdr *msg, struct msghdr *kmsg,
                                              fd_file_handle **handles, size_t fd_count, uint64_t flags,
                                              const struct ucred *cred, bool has_cred)
{
    if ((handles == NULL || fd_count == 0) && !has_cred) {
        kmsg->msg_controllen = 0;
        kmsg->msg_flags = 0;
        return 0;
    }

    size_t rights_len = handles != NULL && fd_count > 0 ? CMSG_SPACE(fd_count * sizeof(int)) : 0;
    size_t cred_len = has_cred ? CMSG_SPACE(sizeof(struct ucred)) : 0;
    size_t out_len = cred_len + rights_len;

    if (kmsg->msg_control == NULL || kmsg->msg_controllen < out_len) {
        unix_msg_release_rights(handles, fd_count);
        kmsg->msg_controllen = 0;
        kmsg->msg_flags = out_len != 0 ? MSG_CTRUNC : 0;
        return 0;
    }

    uint8_t *control = (uint8_t *)calloc(1, out_len);
    if (control == NULL) {
        unix_msg_release_rights(handles, fd_count);
        return -ENOMEM;
    }

    struct msghdr local_msg = {};
    local_msg.msg_control = control;
    local_msg.msg_controllen = out_len;
    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&local_msg);
    if (cmsg == NULL) {
        free(control);
        unix_msg_release_rights(handles, fd_count);
        return -EINVAL;
    }

    bool cloexec = (flags & MSG_CMSG_CLOEXEC) != 0;

    if (has_cred && cred != NULL) {
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_CREDENTIALS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(struct ucred));
        memcpy(CMSG_DATA(cmsg), cred, sizeof(struct ucred));
        cmsg = rights_len != 0 ? CMSG_NXTHDR(&local_msg, cmsg) : NULL;
    }

    if (handles != NULL && fd_count > 0) {
        if (cmsg == NULL) {
            free(control);
            unix_msg_release_rights(handles, fd_count);
            return -EINVAL;
        }

        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(fd_count * sizeof(int));
        int *fds = (int *)CMSG_DATA(cmsg);
        memset(fds, 0, fd_count * sizeof(int));

        for (size_t i = 0; i < fd_count; i++) {
            fd_file_handle *handle = handles[i];
            if (handle == NULL) continue;
            if (cloexec) handle->flags |= O_CLOEXEC;
            else handle->flags &= ~O_CLOEXEC;
            handle->fd = queue_enqueue_lowest(get_current_task()->parent_group->file_open, handle);
            if ((int)handle->fd < 0) {
                handle->fd = (size_t)-1;
                free(control);
                for (size_t j = i; j < fd_count; j++) {
                    if (handles[j] != NULL) {
                        vfs_close(handles[j]->node);
                        free(handles[j]);
                    }
                }
                free(handles);
                return -EMFILE;
            }
            fds[i] = (int)handle->fd;
            if (trace_ptyxis_task())
                write_serial_fmt("[DEBUG-ptyxis] scm-recv fd=%d node=%p type=0x%x fsid=%u handle=%p ref=%u cloexec=%d\n",
                                 fds[i], handle->node, handle->node != NULL ? handle->node->type : 0,
                                 handle->node != NULL ? handle->node->fsid : 0,
                                 handle->node != NULL ? handle->node->handle : NULL,
                                 handle->node != NULL ? handle->node->refcount : 0, cloexec ? 1 : 0);
        }
        free(handles);
        handles = NULL;
    }

    if (!copy_to_user_pagedir(pagedir, kmsg->msg_control, control, out_len)) {
        free(control);
        free(handles);
        return -EFAULT;
    }
    free(control);
    kmsg->msg_controllen = out_len;
    kmsg->msg_flags = 0;
    return 0;
}

static bool process_has_other_live_thread(pcb_t process, tcb_t exiting_thread)
{
    if (process == NULL || process->thread_queue == NULL) return false;

    bool has_live_thread = false;
    spin_lock(&process->thread_queue->lock);
    queue_foreach(process->thread_queue, node)
    {
        tcb_t thread = (tcb_t)node->data;
        if (thread == NULL || thread == exiting_thread) continue;
        if (thread->status == DEATH || thread->status == OUT) continue;
        if (strcmp(thread->name, "Window Message Thread") == 0) continue;

        has_live_thread = true;
        break;
    }
    spin_unlock(&process->thread_queue->lock);
    return has_live_thread;
}

static uint8_t dirent_type_from_node(vfs_node_t node)
{
    if (node->type & file_symlink) return DT_LNK;
    if (node->type & file_none) return DT_REG;
    if (node->type & file_block) return DT_BLK;
    if (node->type & (file_stream | file_ptmx | file_pts)) return DT_CHR;
    if (node->type & file_socket) return DT_SOCK;
    if (node->type & file_dir) return DT_DIR;
    return DT_UNKNOWN;
}

static uint64_t linux_mkdev(uint32_t major, uint32_t minor)
{
    return ((uint64_t)(major & 0xfffU) << 8) | (uint64_t)(minor & 0xffU) |
           ((uint64_t)(minor & 0xfffff00U) << 12);
}

static uint32_t linux_major(uint64_t dev)
{
    return (uint32_t)(((dev >> 8) & 0xfffU) | ((dev >> 32) & 0xfffff000U));
}

static uint32_t linux_minor(uint64_t dev)
{
    return (uint32_t)((dev & 0xffU) | ((dev >> 12) & 0xfffff00U));
}

static page_directory_t *current_user_pagedir()
{
    tcb_t task = get_current_task();
    if (task == NULL || task->parent_group == NULL) return NULL;
    return task->parent_group->pagedir;
}

static int copy_string_from_user(char **out, const char *src, size_t max_len)
{
    if (out == NULL) return -EINVAL;
    *out = NULL;
    if (src == NULL || max_len == 0) return -EINVAL;

    page_directory_t *pagedir = current_user_pagedir();
    if (pagedir == NULL) return -EFAULT;

    char *tmp = (char *)malloc(max_len);
    if (tmp == NULL) return -ENOMEM;

    for (size_t i = 0; i < max_len; i++)
    {
        char c = 0;
        if (!copy_from_user_pagedir(pagedir, &c, src + i, sizeof(c)))
        {
            free(tmp);
            return -EFAULT;
        }
        tmp[i] = c;
        if (c == '\0')
        {
            *out = tmp;
            return 0;
        }
    }

    free(tmp);
    return -ENAMETOOLONG;
}

static uint64_t fill_stat_from_node(vfs_node_t node, struct stat *out)
{
    if (node == NULL || out == NULL) return SYSCALL_FAULT_(EINVAL);
    memset(out, 0, sizeof(*out));
    uint64_t ctime_ns = node->createtime;
    uint64_t mtime_ns = node->writetime;
    uint64_t atime_ns = node->readtime;
    if (ctime_ns == 0) ctime_ns = mtime_ns;
    if (mtime_ns == 0) mtime_ns = ctime_ns;
    if (atime_ns == 0) atime_ns = mtime_ns;
    if (ctime_ns == 0 || mtime_ns == 0 || atime_ns == 0)
    {
        uint64_t now = realtime_ns();
        if (ctime_ns == 0) ctime_ns = now;
        if (mtime_ns == 0) mtime_ns = now;
        if (atime_ns == 0) atime_ns = now;
    }
    out->st_gid     = (int)node->group;
    out->st_uid     = (int)node->owner;
    out->st_ino     = node->inode;
    out->st_size    = node->size == (uint64_t)-1 ? 0 : (long long int)node->size;
    out->st_mode    = node->mode | ((node->type & file_symlink)  ? S_IFLNK
                                   : (node->type & file_dir)    ? S_IFDIR
                                   : (node->type & file_block)  ? S_IFBLK
                                   : (node->type & file_socket) ? S_IFSOCK
                                   : (node->type & file_pipe)   ? S_IFIFO
                                   : (node->type & file_none)   ? S_IFREG
                                   : (node->type & (file_stream | file_ptmx | file_pts)) ? S_IFCHR
                                                                : S_IFREG);
    out->st_nlink   = 1;
    out->st_dev     = (long)node->dev;
    out->st_rdev    = (long)(node->type & file_ptmx ? linux_mkdev(5, 2) :
                             node->type & file_pts  ? linux_mkdev(136, node->inode) :
                                                      node->rdev);
    out->st_blksize = PAGE_SIZE;
    out->st_blocks  = (node->size == (uint64_t)-1) ? 0 : (node->size + PAGE_SIZE - 1) / PAGE_SIZE;
    out->st_atim = (struct timespec){.tv_sec = atime_ns / 1000000000ULL, .tv_nsec = atime_ns % 1000000000ULL};
    out->st_mtim = (struct timespec){.tv_sec = mtime_ns / 1000000000ULL, .tv_nsec = mtime_ns % 1000000000ULL};
    out->st_ctim = (struct timespec){.tv_sec = ctime_ns / 1000000000ULL, .tv_nsec = ctime_ns % 1000000000ULL};
    return 0;
}

static uint32_t current_uid()
{
    tcb_t task = get_current_task();
    return task != NULL && task->parent_group != NULL ? task->parent_group->euid
                                                       : user_uid(task_effective_user());
}

static uint32_t current_gid()
{
    tcb_t task = get_current_task();
    return task != NULL && task->parent_group != NULL ? task->parent_group->egid
                                                       : user_gid(task_effective_user());
}

static uint32_t process_uid(pcb_t process)
{
    return process != NULL ? process->euid : 0;
}

static bool process_is_priority_target(pcb_t process)
{
    return process != NULL && process->status != DEATH && process->status != OUT && process->status != ZOMBIE;
}

sys_(getpriority, int which, int who)
{
    tcb_t current = get_current_task();
    if (current == NULL || current->parent_group == NULL) return SYSCALL_FAULT_(ESRCH);

    int  best_nice = 19;
    bool found     = false;

    switch (which)
    {
    case PRIO_PROCESS:
    {
        pcb_t process = who == 0 ? current->parent_group : found_pcb(who);
        if (!process_is_priority_target(process)) return SYSCALL_FAULT_(ESRCH);
        best_nice = process->nice;
        found     = true;
        break;
    }
    case PRIO_PGRP:
    case PRIO_USER:
    {
        size_t selector = which == PRIO_PGRP ? (who == 0 ? current->parent_group->pgid : (size_t)who)
                                             : (who == 0 ? current_uid() : (size_t)who);
        if (pcb_group_queue == NULL) return SYSCALL_FAULT_(ESRCH);

        spin_lock(&pcb_group_queue->lock);
        queue_foreach(pcb_group_queue, node)
        {
            pcb_t process = (pcb_t)node->data;
            if (!process_is_priority_target(process)) continue;

            bool matches = which == PRIO_PGRP ? process->pgid == selector : process_uid(process) == selector;
            if (!matches) continue;

            if (!found || process->nice < best_nice) best_nice = process->nice;
            found = true;
        }
        spin_unlock(&pcb_group_queue->lock);
        break;
    }
    default: return SYSCALL_FAULT_(EINVAL);
    }

    if (!found) return SYSCALL_FAULT_(ESRCH);
    return 20 - best_nice;
}

static int clamp_nice(int nice)
{
    if (nice < -20) return -20;
    if (nice > 19) return 19;
    return nice;
}

static void process_set_nice(pcb_t process, int nice)
{
    if (process == NULL || process->thread_queue == NULL) return;

    process->nice = nice;
    spin_lock(&process->thread_queue->lock);
    queue_foreach(process->thread_queue, node)
    {
        scheduler_reweight_task((tcb_t)node->data);
    }
    spin_unlock(&process->thread_queue->lock);
}

sys_(setpriority, int which, int who, int nice)
{
    tcb_t current = get_current_task();
    if (current == NULL || current->parent_group == NULL) return SYSCALL_FAULT_(ESRCH);

    nice = clamp_nice(nice);
    switch (which)
    {
    case PRIO_PROCESS:
    {
        pcb_t process = who == 0 ? current->parent_group : found_pcb(who);
        if (!process_is_priority_target(process)) return SYSCALL_FAULT_(ESRCH);
        process_set_nice(process, nice);
        return 0;
    }
    case PRIO_PGRP:
    case PRIO_USER:
    {
        size_t selector = which == PRIO_PGRP ? (who == 0 ? current->parent_group->pgid : (size_t)who)
                                             : (who == 0 ? current_uid() : (size_t)who);
        if (pcb_group_queue == NULL) return SYSCALL_FAULT_(ESRCH);

        bool found = false;
        spin_lock(&pcb_group_queue->lock);
        queue_foreach(pcb_group_queue, node)
        {
            pcb_t process = (pcb_t)node->data;
            if (!process_is_priority_target(process)) continue;

            bool matches = which == PRIO_PGRP ? process->pgid == selector : process_uid(process) == selector;
            if (!matches) continue;

            process_set_nice(process, nice);
            found = true;
        }
        spin_unlock(&pcb_group_queue->lock);
        return found ? 0 : SYSCALL_FAULT_(ESRCH);
    }
    default: return SYSCALL_FAULT_(EINVAL);
    }
}

static void stamp_node_owner(vfs_node_t node)
{
    if (node == NULL) return;
    node->owner = current_uid();
    node->group = current_gid();
}

static uint64_t stat_kernel_path(const char *path, struct stat *out)
{
    if (path == NULL || out == NULL) return SYSCALL_FAULT_(EINVAL);
    vfs_node_t node = vfs_open(path);
    if (node == NULL) return SYSCALL_FAULT_(ENOENT);
    uint64_t ret = fill_stat_from_node(node, out);
    vfs_close(node);
    return ret;
}

static uint64_t lstat_kernel_path(const char *path, struct stat *out)
{
    if (path == NULL || out == NULL) return SYSCALL_FAULT_(EINVAL);
    vfs_node_t node = vfs_open_no_follow(path);
    if (node == NULL) return SYSCALL_FAULT_(ENOENT);
    uint64_t ret = fill_stat_from_node(node, out);
    vfs_close(node);
    return ret;
}

static int resolve_user_path_at(int dirfd, char *pathname, char **resolved);

struct linux_file_handle_header
{
    uint32_t handle_bytes;
    int32_t  handle_type;
};

struct xj380_file_handle
{
    struct linux_file_handle_header header;
    uint64_t                        inode;
    uint32_t                        device;
    uint16_t                        filesystem;
    uint16_t                        type;
};

sys_(name_to_handle_at, int dirfd, char *pathname, void *handle, int *mount_id, uint32_t flags)
{
    if (pathname == NULL || handle == NULL) return SYSCALL_FAULT_(EINVAL);
    if ((flags & ~AT_SYMLINK_NOFOLLOW) != 0) return SYSCALL_FAULT_(EINVAL);

    page_directory_t *pagedir = current_user_pagedir();
    struct linux_file_handle_header header = {};
    if (!copy_from_user_pagedir(pagedir, &header, handle, sizeof(header))) return SYSCALL_FAULT_(EFAULT);

    constexpr uint32_t required_bytes = sizeof(struct xj380_file_handle) - sizeof(header);
    if (header.handle_bytes < required_bytes)
    {
        header.handle_bytes = required_bytes;
        if (!copy_to_user_pagedir(pagedir, handle, &header, sizeof(header))) return SYSCALL_FAULT_(EFAULT);
        return SYSCALL_FAULT_(EOVERFLOW);
    }

    char *resolved = NULL;
    int path_ret = resolve_user_path_at(dirfd, pathname, &resolved);
    if (path_ret < 0) return SYSCALL_FAULT_(-path_ret);

    vfs_node_t node = (flags & AT_SYMLINK_NOFOLLOW) ? vfs_open_no_follow(resolved) : vfs_open(resolved);
    free(resolved);
    if (node == NULL) return SYSCALL_FAULT_(ENOENT);

    struct xj380_file_handle result = {};
    result.header.handle_bytes = required_bytes;
    result.header.handle_type  = 1;
    result.inode               = node->inode;
    result.device              = (uint32_t)node->dev;
    result.filesystem          = node->fsid;
    result.type                = node->type;
    int stable_mount_id        = node->root != NULL && node->root->inode != 0 ? (int)node->root->inode : 1;
    vfs_close(node);

    if (!copy_to_user_pagedir(pagedir, handle, &result, sizeof(result))) return SYSCALL_FAULT_(EFAULT);
    if (mount_id != NULL && !copy_to_user_pagedir(pagedir, mount_id, &stable_mount_id, sizeof(stable_mount_id)))
        return SYSCALL_FAULT_(EFAULT);
    return 0;
}

static bool busybox_debug_current_linux_abi()
{
#if !CONFIG_KERNEL_BUSYBOX_DEBUG
    return false;
#else
    tcb_t task = get_current_task();
    return task != NULL && task->parent_group != NULL && task->parent_group->linux_abi;
#endif
}

static uint64_t copy_stat_to_user(struct stat *user_stat, const struct stat *kstat)
{
    if (user_stat == NULL || kstat == NULL) return SYSCALL_FAULT_(EINVAL);
    page_directory_t *pagedir = current_user_pagedir();
    if (!copy_to_user_pagedir(pagedir, user_stat, kstat, sizeof(*kstat))) return SYSCALL_FAULT_(EFAULT);
    return 0;
}

static uint64_t statfs_kernel_node(vfs_node_t node, struct statfs *buf)
{
    if (node == NULL || buf == NULL) return SYSCALL_FAULT_(EINVAL);
    vfs_filesystem_t filesystem = get_filesystem_node(node);
    if (filesystem == NULL) return SYSCALL_FAULT_(EINVAL);

    static constexpr uint64_t kDefaultFsBlockSize = PAGE_SIZE;
    static constexpr uint64_t kDefaultFsBlocks    = (128ULL * 1024ULL * 1024ULL) / kDefaultFsBlockSize;
    static constexpr uint64_t kDefaultFsBavail    = (96ULL * 1024ULL * 1024ULL) / kDefaultFsBlockSize;

    struct statfs kbuf;
    memset(&kbuf, 0, sizeof(kbuf));
    kbuf.f_type    = filesystem->magic;
    kbuf.f_bsize   = node->blksz != 0 ? node->blksz : kDefaultFsBlockSize;
    kbuf.f_frsize  = kbuf.f_bsize;
    kbuf.f_blocks  = kDefaultFsBlocks;
    kbuf.f_bfree   = kDefaultFsBavail;
    kbuf.f_bavail  = kDefaultFsBavail;
    kbuf.f_files   = 1024 * 1024;
    kbuf.f_ffree   = 1024 * 1024;
    kbuf.f_namelen = 255;

    if (strcmp(filesystem->name, "fatfs") == 0)
    {
        struct statfs fatfs_buf;
        if (fatfs_statfs(node, &fatfs_buf) == EOK) kbuf = fatfs_buf;
    }

    if (!copy_to_user_pagedir(current_user_pagedir(), buf, &kbuf, sizeof(kbuf))) return SYSCALL_FAULT_(EFAULT);
    return 0;
}

static int resolve_user_path_at(int dirfd, char *pathname, char **resolved)
{
    if (resolved == NULL) return -EINVAL;
    *resolved = NULL;

    char *kpath = NULL;
    int ret = copy_string_from_user(&kpath, pathname, USER_PATH_MAX);
    if (ret < 0) return ret;

    char *path = at_resolve_pathname(dirfd, kpath);
    free(kpath);
    if (path == NULL) return -ENOENT;

    *resolved = path;
    return 0;
}

static bool pipe_write_would_block(fd_file_handle *handle, size_t size)
{
    if (handle == NULL || handle->node == NULL || !(handle->node->type & file_pipe) ||
        !(handle->flags & O_NONBLOCK))
        return false;

    pipe_specific_t *spec = (pipe_specific_t *)handle->node->handle;
    pipe_info_t *pipe = spec != NULL ? spec->info : NULL;
    if (pipe == NULL || !spec->write) return false;

    spin_lock(&pipe->lock);
    bool would_block = pipe->read_fds != 0 && PIPE_BUFF - pipe->ptr < size;
    spin_unlock(&pipe->lock);
    return would_block;
}

static int64_t write_from_user_buffer(fd_file_handle *handle, const uint8_t *buffer, size_t size, bool socket_mode)
{
    if (handle == NULL || (buffer == NULL && size > 0)) return -EINVAL;
    if (size == 0) return socket_mode ? socket_write(handle->node, NULL, 0) : 0;

    pcb_t process = get_current_task()->parent_group;
    size_t bounce_bytes = MIN(size, USER_IO_BOUNCE_BYTES);
    uint8_t *bounce = (uint8_t *)malloc(bounce_bytes);
    if (bounce == NULL) return -ENOMEM;

    size_t total = 0;
    bool   use_offset = !socket_mode && sys_fd_uses_offset(handle);
    while (total < size)
    {
        size_t chunk = MIN(size - total, bounce_bytes);
        if (!socket_mode && (handle->node->type & file_pipe) && (handle->flags & O_NONBLOCK))
            chunk = MIN(chunk, (size_t)PIPE_BUFF);
        if (pipe_write_would_block(handle, chunk))
        {
            free(bounce);
            return total > 0 ? (int64_t)total : -EAGAIN;
        }
        if (!copy_from_user_pagedir(process->pagedir, bounce, buffer + total, chunk))
        {
            free(bounce);
            return total > 0 ? (int64_t)total : -EFAULT;
        }

        if (socket_mode)
        {
            ssize_t wrote = socket_write(handle->node, bounce, chunk);
            if (wrote < 0)
            {
                free(bounce);
                return total > 0 ? (int64_t)total : wrote;
            }
            total += (size_t)wrote;
            if ((size_t)wrote < chunk) break;
            continue;
        }

        size_t write_offset = use_offset ? handle->offset : 0;
        size_t wrote        = vfs_write(handle->node, bounce, write_offset, chunk);
        int64_t wrote_status = vfs_io_status(wrote);
        if ((handle->node->type & file_pipe) && wrote_status == -EPIPE)
        {
            free(bounce);
            signal_send_process(process, SIGPIPE);
            return total > 0 ? (int64_t)total : -EPIPE;
        }
        if (wrote_status < 0)
        {
            free(bounce);
            return total > 0 ? (int64_t)total : wrote_status;
        }
        if (use_offset) handle->offset += (size_t)wrote_status;
        total += (size_t)wrote_status;
        if ((size_t)wrote_status < chunk) break;
    }

    free(bounce);
    if (!socket_mode) vfs_update(handle->node);
    return (int64_t)total;
}

static bool trace_xbps_task()
{
#if !CONFIG_KERNEL_LINUX_OUTPUT_MIRROR
    return false;
#else
    tcb_t task = get_current_task();
    if (task == NULL || task->parent_group == NULL || !task->parent_group->linux_abi) return false;
    return strstr(task->name, "xbps") != NULL || strstr(task->parent_group->name, "xbps") != NULL ||
           strstr(task->name, "bash") != NULL || strstr(task->parent_group->name, "bash") != NULL ||
           strstr(task->name, "dbus") != NULL || strstr(task->parent_group->name, "dbus") != NULL ||
           strstr(task->name, "udev") != NULL || strstr(task->parent_group->name, "udev") != NULL ||
           strstr(task->name, "weston") != NULL || strstr(task->parent_group->name, "weston") != NULL ||
           strstr(task->name, "ptyxis") != NULL || strstr(task->parent_group->name, "ptyxis") != NULL ||
           strstr(task->name, "seatd") != NULL || strstr(task->parent_group->name, "seatd") != NULL ||
           strstr(task->name, "xfce") != NULL || strstr(task->parent_group->name, "xfce") != NULL ||
           strstr(task->name, "xfconf") != NULL || strstr(task->parent_group->name, "xfconf") != NULL ||
           strstr(task->name, "Thunar") != NULL || strstr(task->parent_group->name, "Thunar") != NULL ||
           strstr(task->name, "xfsettingsd") != NULL || strstr(task->parent_group->name, "xfsettingsd") != NULL ||
           strstr(task->name, "gdbus") != NULL || strstr(task->parent_group->name, "gdbus") != NULL ||
           strstr(task->name, "gio") != NULL || strstr(task->parent_group->name, "gio") != NULL;
#endif
}

static bool trace_ptyxis_task()
{
    tcb_t task = get_current_task();
    pcb_t process = task != NULL ? task->parent_group : NULL;
    if (task == NULL || process == NULL) return false;
    return strstr(task->name, "ptyxis") != NULL || strstr(process->name, "ptyxis") != NULL ||
           (process->exe_path != NULL && strstr(process->exe_path, "ptyxis") != NULL);
}

static bool trace_pango_task()
{
#if !CONFIG_KERNEL_UDEV_TRACE
    return false;
#else
    tcb_t task = get_current_task();
    if (task == NULL || task->parent_group == NULL || !task->parent_group->linux_abi) return false;
    return strstr(task->name, "pango") != NULL || strstr(task->parent_group->name, "pango") != NULL ||
           strstr(task->name, "fontcon") != NULL || strstr(task->parent_group->name, "fontcon") != NULL;
#endif
}

static bool trace_udev_task()
{
#if !CONFIG_KERNEL_UDEV_TRACE
    return false;
#else
    tcb_t task = get_current_task();
    if (task == NULL || task->parent_group == NULL || !task->parent_group->linux_abi) return false;
    return trace_pango_task() || strstr(task->name, "bash") != NULL ||
           strstr(task->parent_group->name, "bash") != NULL ||
           strstr(task->name, "dbus") != NULL || strstr(task->parent_group->name, "dbus") != NULL ||
           strstr(task->name, "udev") != NULL || strstr(task->parent_group->name, "udev") != NULL ||
           strstr(task->name, "weston") != NULL || strstr(task->parent_group->name, "weston") != NULL ||
           strstr(task->name, "seatd") != NULL || strstr(task->parent_group->name, "seatd") != NULL ||
           strstr(task->name, "xfce") != NULL || strstr(task->parent_group->name, "xfce") != NULL ||
           strstr(task->name, "xfconf") != NULL || strstr(task->parent_group->name, "xfconf") != NULL ||
           strstr(task->name, "Thunar") != NULL || strstr(task->parent_group->name, "Thunar") != NULL ||
           strstr(task->name, "xfsettingsd") != NULL || strstr(task->parent_group->name, "xfsettingsd") != NULL ||
           strstr(task->name, "gdbus") != NULL || strstr(task->parent_group->name, "gdbus") != NULL ||
           strstr(task->name, "gio") != NULL || strstr(task->parent_group->name, "gio") != NULL ||
           strstr(task->name, "find") != NULL || strstr(task->parent_group->name, "find") != NULL ||
           strstr(task->name, "ls") != NULL || strstr(task->parent_group->name, "ls") != NULL;
#endif
}

static bool trace_udev_path(const char *path)
{
#if !CONFIG_KERNEL_UDEV_TRACE
    (void)path;
    return false;
#else
    if (path == NULL) return trace_udev_task();
    return trace_udev_task() || strstr(path, "/dev") != NULL || strstr(path, "/sys") != NULL ||
           strstr(path, "/run/udev") != NULL || strstr(path, "/run/dbus") != NULL ||
           strstr(path, "card0") != NULL || strstr(path, "event") != NULL;
#endif
}

static void trace_udev_node(const char *op, const char *path, vfs_node_t node, int64_t ret)
{
    if (!trace_udev_path(path)) return;
    write_serial_fmt("[udev-trace] sys:%s task=%s path=%s ret=%lld node=%p type=0x%x fsid=%u handle=%p rdev=%llu size=%llu child=%llu ref=%u\n",
                     op != NULL ? op : "?",
                     get_current_task() != NULL ? get_current_task()->name : "(null)",
                     path != NULL ? path : "(null)",
                     (long long)ret,
                     node,
                     node != NULL ? node->type : 0,
                     node != NULL ? node->fsid : 0,
                     node != NULL ? node->handle : NULL,
                     node != NULL ? (unsigned long long)node->rdev : 0,
                     node != NULL ? (unsigned long long)node->size : 0,
                     node != NULL ? (unsigned long long)list_length(node->child) : 0,
                     node != NULL ? node->refcount : 0);
}

static void trace_udev_fd_result(const char *op, int fd, fd_file_handle *handle, uint64_t arg_a, uint64_t arg_b,
                                 int64_t ret)
{
    vfs_node_t node = handle != NULL ? handle->node : NULL;
    char *path = node != NULL ? vfs_get_fullpath(node) : NULL;
    if (!trace_udev_path(path))
    {
        free(path);
        return;
    }
    if (trace_pango_task())
    {
        static uint32_t pango_fd_trace_count = 0;
        if (pango_fd_trace_count++ >= 256)
        {
            free(path);
            return;
        }
    }

    write_serial_fmt("[udev-trace] sys:%s task=%s fd=%d path=%s ret=%lld arg_a=%llu arg_b=%llu flags=0x%llx off=%llu node=%p type=0x%x fsid=%u handle=%p rdev=%llu size=%llu child=%llu ref=%u\n",
                     op != NULL ? op : "?",
                     get_current_task() != NULL ? get_current_task()->name : "(null)",
                     fd,
                     path != NULL ? path : "(null)",
                     (long long)ret,
                     (unsigned long long)arg_a,
                     (unsigned long long)arg_b,
                     handle != NULL ? (unsigned long long)handle->flags : 0ULL,
                     handle != NULL ? (unsigned long long)handle->offset : 0ULL,
                     node,
                     node != NULL ? node->type : 0,
                     node != NULL ? node->fsid : 0,
                     node != NULL ? node->handle : NULL,
                     node != NULL ? (unsigned long long)node->rdev : 0,
                     node != NULL ? (unsigned long long)node->size : 0,
                     node != NULL ? (unsigned long long)list_length(node->child) : 0,
                     node != NULL ? node->refcount : 0);
    free(path);
}

static void trace_udev_sockaddr(const char *op, const struct sockaddr *addr, socklen_t addrlen)
{
    if (!trace_udev_task()) return;
    if (addr == NULL)
    {
        write_serial_fmt("[udev-trace] sys:%s sockaddr=null len=%u\n",
                         op != NULL ? op : "?",
                         (unsigned)addrlen);
        return;
    }

    switch (addr->sa_family)
    {
    case AF_NETLINK:
    {
        const struct sockaddr_nl *nl = (const struct sockaddr_nl *)addr;
        uint32_t pid = addrlen >= sizeof(struct sockaddr_nl) ? nl->nl_pid : 0;
        uint32_t groups = addrlen >= sizeof(struct sockaddr_nl) ? nl->nl_groups : 0;
        write_serial_fmt("[udev-trace] sys:%s sockaddr=netlink len=%u pid=%u groups=0x%x\n",
                         op != NULL ? op : "?",
                         (unsigned)addrlen,
                         pid,
                         groups);
        break;
    }
    case AF_UNIX:
    {
        const struct sockaddr_un *un = (const struct sockaddr_un *)addr;
        size_t path_len = addrlen > sizeof(sa_family_t) ? (size_t)addrlen - sizeof(sa_family_t) : 0;
        write_serial_fmt("[udev-trace] sys:%s sockaddr=unix len=%u path=%.*s\n",
                         op != NULL ? op : "?",
                         (unsigned)addrlen,
                         (int)MIN(path_len, (size_t)100),
                         un->sun_path);
        break;
    }
    case AF_INET:
    {
        const struct sockaddr_in *in = (const struct sockaddr_in *)addr;
        write_serial_fmt("[udev-trace] sys:%s sockaddr=inet len=%u addr=0x%x port=0x%x\n",
                         op != NULL ? op : "?",
                         (unsigned)addrlen,
                         addrlen >= sizeof(struct sockaddr_in) ? in->sin_addr.s_addr : 0,
                         addrlen >= sizeof(struct sockaddr_in) ? in->sin_port : 0);
        break;
    }
    default:
        write_serial_fmt("[udev-trace] sys:%s sockaddr=family-%u len=%u\n",
                         op != NULL ? op : "?",
                         (unsigned)addr->sa_family,
                         (unsigned)addrlen);
        break;
    }
}

static bool trace_xfce_task()
{
#if !CONFIG_KERNEL_UDEV_TRACE
    return false;
#else
    tcb_t task = get_current_task();
    if (task == NULL || task->parent_group == NULL || !task->parent_group->linux_abi) return false;
    return strstr(task->name, "xfce") != NULL || strstr(task->parent_group->name, "xfce") != NULL ||
           strstr(task->name, "xfconf") != NULL || strstr(task->parent_group->name, "xfconf") != NULL ||
           strstr(task->name, "Thunar") != NULL || strstr(task->parent_group->name, "Thunar") != NULL ||
           strstr(task->name, "xfsettingsd") != NULL || strstr(task->parent_group->name, "xfsettingsd") != NULL ||
           strstr(task->name, "gdbus") != NULL || strstr(task->parent_group->name, "gdbus") != NULL ||
           strstr(task->name, "gio") != NULL || strstr(task->parent_group->name, "gio") != NULL ||
           strstr(task->name, "dbus") != NULL || strstr(task->parent_group->name, "dbus") != NULL;
#endif
}

static void mirror_linux_output_to_serial(const char *tag, const uint8_t *buffer, size_t size)
{
#if !CONFIG_KERNEL_LINUX_OUTPUT_MIRROR
    (void)tag;
    (void)buffer;
    (void)size;
    return;
#else
    static constexpr size_t OUTPUT_SERIAL_CHUNK = 256;
    if (buffer == NULL || size == 0) return;

    tcb_t task = get_current_task();
    if (task == NULL || task->parent_group == NULL || !task->parent_group->linux_abi) return;

    char bounce[OUTPUT_SERIAL_CHUNK + 1];
    size_t total = 0;
    while (total < size)
    {
        size_t chunk = MIN(size - total, OUTPUT_SERIAL_CHUNK);
        if (!copy_from_user_pagedir(task->parent_group->pagedir, bounce, buffer + total, chunk)) break;
        bounce[chunk] = '\0';
        write_serial_fmt("[%s %s] %s", tag, task->name, bounce);
        total += chunk;
    }
#endif
}

static size_t ioctl_arg_size(uint32_t request)
{
    /*
     * DRM has nested userspace pointers and the DRM driver already follows the
     * Linux/naos model of copying the top-level ioctl struct itself.
     */
    if (_IOC_TYPE(request) == 'd') return 0;

    if (_IOC_TYPE(request) == 'E')
    {
        switch (_IOC_NR(request))
        {
        case 0x90: /* EVIOCGRAB */
        case 0x91: /* EVIOCREVOKE */
            return 0;
        default:
            break;
        }
    }

    size_t encoded = _IOC_SIZE(request);
    if (encoded != 0 && encoded <= 4096) return encoded;
    if (_IOC_TYPE(request) == 'E')
    {
        switch (_IOC_NR(request))
        {
        case 0x01:
            return sizeof(int);
        case 0x02:
            return sizeof(struct input_id);
        case 0x03:
            return sizeof(unsigned int) * 2;
        default:
            if (_IOC_NR(request) >= 0x40 && _IOC_NR(request) < 0x40 + ABS_CNT)
                return sizeof(struct input_absinfo);
            return 0;
        }
    }
    switch (request)
    {
    case TCGETS:
    case TCSETS:
    case TCSETSW:
    case TCSETSF:
        return sizeof(struct termios);
    case TCGETS2:
    case TCSETS2:
    case TCSETSW2:
    case TCSETSF2:
        return sizeof(struct termios2);
    case TIOCGWINSZ:
    case TIOCSWINSZ:
        return sizeof(struct winsize);
    case TIOCGPTN:
    case TIOCSPTLCK:
    case TIOCGPTLCK:
    case TIOCGPGRP:
    case TIOCSPGRP:
    case TIOCGETD:
    case TIOCSETD:
    case TIOCGSID:
    case TIOCPKT:
    case TIOCGPKT:
    case TIOCGDEV:
    case TIOCOUTQ:
    case FIONREAD:
    case TIOCMGET:
    case TIOCMBIS:
    case TIOCMBIC:
    case TIOCMSET:
    case FIONBIO:
    case KDGETMODE:
    case KDGKBMODE:
    case VT_OPENQRY:
        return sizeof(int);
    case VT_GETMODE:
    case VT_SETMODE:
        return sizeof(struct vt_mode);
    case VT_GETSTATE:
        return sizeof(struct vt_stat);
    case FBIOGET_FSCREENINFO:
        return sizeof(struct fb_fix_screeninfo);
    case FBIOGET_VSCREENINFO:
    case FBIOPUT_VSCREENINFO:
    case FBIOPAN_DISPLAY:
        return sizeof(struct fb_var_screeninfo);
    default:
        return 0;
    }
}

static bool ioctl_writes_user(uint32_t request)
{
    if (_IOC_DIR(request) & _IOC_READ) return true;
    if (_IOC_TYPE(request) == 'E')
    {
        uint32_t nr = _IOC_NR(request);
        return nr == 0x01 || nr == 0x02 || nr == 0x03 || nr == 0x06 || nr == 0x07 || nr == 0x08 || nr == 0x09 ||
               nr == 0x18 || nr == 0x19 || nr == 0x1a || nr == 0x1b || nr >= 0x20;
    }
    switch (request)
    {
    case TCGETS:
    case TCGETS2:
    case TIOCGWINSZ:
    case TIOCGPTN:
    case TIOCGPTLCK:
    case TIOCGPGRP:
    case TIOCGETD:
    case TIOCGSID:
    case TIOCGPKT:
    case TIOCGDEV:
    case TIOCOUTQ:
    case FIONREAD:
    case TIOCMGET:
    case KDGETMODE:
    case KDGKBMODE:
    case VT_OPENQRY:
    case VT_GETMODE:
    case VT_GETSTATE:
    case FBIOGET_FSCREENINFO:
    case FBIOGET_VSCREENINFO:
    case FBIOPUT_VSCREENINFO:
    case FBIOPAN_DISPLAY:
        return true;
    default:
        return false;
    }
}

static bool ioctl_reads_user(uint32_t request)
{
    if (_IOC_DIR(request) & _IOC_WRITE) return true;
    if (_IOC_TYPE(request) == 'E')
    {
        uint32_t nr = _IOC_NR(request);
        return nr == 0xa0 || nr == 0x90 || (nr >= 0xc0 && nr < 0xc0 + ABS_CNT);
    }
    switch (request)
    {
    case TCSETS:
    case TCSETSW:
    case TCSETSF:
    case TCSETS2:
    case TCSETSW2:
    case TCSETSF2:
    case TIOCSWINSZ:
    case TIOCSPTLCK:
    case TIOCSPGRP:
    case TIOCSETD:
    case TIOCPKT:
    case TIOCMBIS:
    case TIOCMBIC:
    case TIOCMSET:
    case FIONBIO:
    case VT_SETMODE:
    case FBIOPUT_VSCREENINFO:
    case FBIOPAN_DISPLAY:
        return true;
    default:
        return false;
    }
}

static int64_t read_to_user_buffer(fd_file_handle *handle, uint8_t *buffer, size_t size, bool socket_mode,
                                   size_t offset, bool update_offset)
{
    if (handle == NULL || buffer == NULL) return -EINVAL;
    if (size == 0) return 0;

    page_directory_t *pagedir = current_user_pagedir();
    size_t bounce_bytes = MIN(size, USER_IO_BOUNCE_BYTES);
    uint8_t *bounce = (uint8_t *)malloc(bounce_bytes);
    if (bounce == NULL) return -ENOMEM;

    size_t total = 0;
    while (total < size)
    {
        size_t chunk = MIN(size - total, bounce_bytes);
        ssize_t read_now;
        if (socket_mode)
        {
            read_now = socket_read(handle->node, bounce, chunk);
            if (read_now < 0)
            {
                free(bounce);
                return total > 0 ? (int64_t)total : read_now;
            }
        }
        else
        {
            size_t got = vfs_read(handle->node, bounce, offset + total, chunk);
            int64_t got_status = vfs_io_status(got);
            if (got_status < 0)
            {
                free(bounce);
                return total > 0 ? (int64_t)total : got_status;
            }
            read_now = (ssize_t)got_status;
        }

        if (read_now == 0) break;
        if ((size_t)read_now > chunk)
        {
            free(bounce);
            return total > 0 ? (int64_t)total : -EIO;
        }
        if (!copy_to_user_pagedir(pagedir, buffer + total, bounce, (size_t)read_now))
        {
            free(bounce);
            return total > 0 ? (int64_t)total : -EFAULT;
        }

        total += (size_t)read_now;
        if ((size_t)read_now < chunk) break;
    }

    free(bounce);
    if (update_offset && sys_fd_uses_offset(handle)) handle->offset += total;
    return (int64_t)total;
}

static int64_t pipe_read_to_user_buffer(fd_file_handle *handle, uint8_t *buffer, size_t size)
{
    if (handle == NULL || handle->node == NULL || buffer == NULL) return -EINVAL;
    if (size == 0) return 0;

    size_t bounce_bytes = MIN(size, USER_IO_BOUNCE_BYTES);
    uint8_t *bounce = (uint8_t *)malloc(bounce_bytes);
    if (bounce == NULL) return -ENOMEM;

    size_t got = vfs_read(handle->node, bounce, 0, bounce_bytes);
    int64_t got_status = vfs_io_status(got);
    if (got_status < 0)
    {
        free(bounce);
        return got_status;
    }
    got = (size_t)got_status;

    if (got > bounce_bytes)
    {
        free(bounce);
        return -EIO;
    }
    if (got != 0 && !copy_to_user_pagedir(current_user_pagedir(), buffer, bounce, got))
    {
        free(bounce);
        return -EFAULT;
    }

    free(bounce);
    return (int64_t)got;
}

static bool wait4_pid_matches(pcb_t parent, pcb_t child, long pid)
{
    if (child == NULL) return false;
    if (pid > 0) return (long)child->pid == pid;
    if (pid == 0) return parent != NULL && child->pgid == parent->pgid;
    if (pid < -1) return child->pgid == (size_t)-pid;
    return pid == -1;
}

static bool waitid_child_matches(pcb_t parent, pcb_t child, int idtype, uint64_t id)
{
    if (child == NULL) return false;

    switch (idtype)
    {
    case 0: /* P_ALL */
        return true;
    case 1: /* P_PID */
        return child->pid == id;
    case 2: /* P_PGID */
    {
        uint64_t pgid = id != 0 ? id : (parent != NULL ? parent->pgid : 0);
        return child->pgid == pgid;
    }
    default:
        return false;
    }
}

static pcb_t wait4_find_child(pcb_t parent, long pid)
{
    if (parent == NULL || parent->child_pcb == NULL) return NULL;

    pcb_t found = NULL;
    spin_lock(&parent->child_pcb->lock);
    queue_foreach(parent->child_pcb, node)
    {
        pcb_t child = (pcb_t)node->data;
        if (wait4_pid_matches(parent, child, pid))
        {
            found = child;
            break;
        }
    }
    spin_unlock(&parent->child_pcb->lock);

    return found;
}

static pcb_t waitid_find_child(pcb_t parent, int idtype, uint64_t id)
{
    if (parent == NULL || parent->child_pcb == NULL) return NULL;

    pcb_t found = NULL;
    spin_lock(&parent->child_pcb->lock);
    queue_foreach(parent->child_pcb, node)
    {
        pcb_t child = (pcb_t)node->data;
        if (waitid_child_matches(parent, child, idtype, id))
        {
            found = child;
            break;
        }
    }
    spin_unlock(&parent->child_pcb->lock);

    return found;
}

static pcb_t wait4_find_zombie_child(pcb_t parent, long pid)
{
    if (parent == NULL || parent->child_pcb == NULL) return NULL;

    pcb_t found = NULL;
    spin_lock(&parent->child_pcb->lock);
    queue_foreach(parent->child_pcb, node)
    {
        pcb_t child = (pcb_t)node->data;
        if (child != NULL && child->status == ZOMBIE && wait4_pid_matches(parent, child, pid))
        {
            found = child;
            break;
        }
    }
    spin_unlock(&parent->child_pcb->lock);

    return found;
}

static pcb_t waitid_find_zombie_child(pcb_t parent, int idtype, uint64_t id)
{
    if (parent == NULL || parent->child_pcb == NULL) return NULL;

    pcb_t found = NULL;
    spin_lock(&parent->child_pcb->lock);
    queue_foreach(parent->child_pcb, node)
    {
        pcb_t child = (pcb_t)node->data;
        if (child != NULL && child->status == ZOMBIE && waitid_child_matches(parent, child, idtype, id))
        {
            found = child;
            break;
        }
    }
    spin_unlock(&parent->child_pcb->lock);

    return found;
}

static ipc_message_t wait4_pop_exit_message(pcb_t parent, long pid, bool wait)
{
    if (parent == NULL || parent->ipc_queue == NULL) return NULL;

    while (true)
    {
        size_t remaining = parent->ipc_queue->size;
        for (size_t i = 0; i < remaining; ++i)
        {
            ipc_message_t message = (ipc_message_t)queue_dequeue(parent->ipc_queue);
            if (message == NULL) break;

            pcb_t child = message->type == IPC_MSG_TYPE_EPID ? wait4_find_child(parent, message->pid) : NULL;
            if (message->type == IPC_MSG_TYPE_EPID && wait4_pid_matches(parent, child, pid)) return message;

            message->index = lock_queue_enqueue(parent->ipc_queue, message);
        }

        if (!wait) return NULL;

        scheduler_sleep_ns(1000000ULL);
    }
}

static ipc_message_t waitid_pop_exit_message(pcb_t parent, int idtype, uint64_t id, bool wait)
{
    if (parent == NULL || parent->ipc_queue == NULL) return NULL;

    while (true)
    {
        size_t remaining = parent->ipc_queue->size;
        for (size_t i = 0; i < remaining; ++i)
        {
            ipc_message_t message = (ipc_message_t)queue_dequeue(parent->ipc_queue);
            if (message == NULL) break;

            pcb_t child = message->type == IPC_MSG_TYPE_EPID ? waitid_find_child(parent, 1, (uint64_t)message->pid) : NULL;
            if (message->type == IPC_MSG_TYPE_EPID && waitid_child_matches(parent, child, idtype, id)) return message;

            message->index = lock_queue_enqueue(parent->ipc_queue, message);
        }

        if (!wait) return NULL;

        scheduler_sleep_ns(1000000ULL);
    }
}

static void wait4_discard_exit_message(pcb_t parent, int pid)
{
    ipc_message_t message = wait4_pop_exit_message(parent, pid, false);
    if (message != NULL) free(message);
}

static void waitid_requeue_exit_message(pcb_t parent, ipc_message_t message)
{
    if (parent == NULL || parent->ipc_queue == NULL || message == NULL)
    {
        free(message);
        return;
    }
    message->index = lock_queue_enqueue(parent->ipc_queue, message);
}

static uint64_t wait4_reap_child(pcb_t parent, pcb_t child, int *status, struct rusage *rusage)
{
    if (parent == NULL || child == NULL) return SYSCALL_FAULT_(ECHILD);

    uint64_t child_pid = child->pid;
    if (status != NULL)
    {
        int wait_status = (child->exit_code & 0xff) << 8;
        if (!copy_to_user_pagedir(parent->pagedir, status, &wait_status, sizeof(wait_status)))
        {
            return SYSCALL_FAULT_(EFAULT);
        }
    }
    if (rusage != NULL)
    {
        struct rusage usage;
        memset(&usage, 0, sizeof(usage));
        if (!copy_to_user_pagedir(parent->pagedir, rusage, &usage, sizeof(usage)))
            return SYSCALL_FAULT_(EFAULT);
    }

    wait4_discard_exit_message(parent, child_pid);
    if (trace_xbps_wait_task())
    {
        write_serial_fmt("[DEBUG-xbps-wait] reap parent=%s pid=%llu child=%s child_pid=%llu exit=%d status=%d\n",
                         parent->name,
                         (unsigned long long)parent->pid,
                         child->name,
                         (unsigned long long)child_pid,
                         child->exit_code,
                         child->status);
    }
    kill_proc(child, child->exit_code, false);
    return child_pid;
}

static int waitid_copy_siginfo(pcb_t parent, pcb_t child, siginfo_t *infop)
{
    if (infop == NULL) return 0;

    siginfo_t info;
    memset(&info, 0, sizeof(info));
    info.si_signo = SIGCHLD;
    info.si_errno = 0;
    info.si_code  = 1; /* CLD_EXITED */
    info._sifields._sigchld.si_pid = (int32_t)child->pid;
    info._sifields._sigchld.si_uid = 0;
    info._sifields._sigchld.si_status = child->exit_code & 0xff;

    if (!copy_to_user_pagedir(parent->pagedir, infop, &info, sizeof(info))) return -EFAULT;
    return 0;
}

sys_(exit, int exit_code)
{
    tcb_t exit_thread = get_current_task();
    pcb_t  exit_process = exit_thread != NULL ? exit_thread->parent_group : NULL;
    if (exit_thread == NULL || exit_process == NULL)
    {
        open_interrupt;
        cpu_hlt;
    }

    write_serial_fmt("sys_exit: Thread %s exit with code %d.\n", exit_thread->name, exit_code);

    close_interrupt;
    if (process_has_other_live_thread(exit_process, exit_thread))
    {
        kill_thread(exit_thread);
    }
    else
    {
        kill_proc(exit_process, exit_code, true);
    }
    open_interrupt;
    scheduler_yield();
    cpu_hlt;
    return 0;
}

static uint64_t open_kernel_path(char *path0, uint64_t flags, uint64_t mode)
{
    char *normalized_path = strdup(path0);
    if (normalized_path == NULL) return SYSCALL_FAULT_(ENOMEM);

    bool created = false;
    vfs_node_t node = vfs_open(path0);
    if (node == NULL)
    {
        if (trace_udev_path(path0))
        {
            write_serial_fmt("[udev-trace] sys:open lookup-miss task=%s path=%s flags=0x%llx mode=0%llo creat=%d\n",
                             get_current_task() != NULL ? get_current_task()->name : "(null)",
                             path0 != NULL ? path0 : "(null)",
                             (unsigned long long)flags,
                             (unsigned long long)mode,
                             (flags & O_CREAT) ? 1 : 0);
        }
        if (flags & O_CREAT)
        {
            errno_t create_ret = (flags & O_DIRECTORY) ? vfs_mkdir(normalized_path) : vfs_mkfile(normalized_path);
            if (path_shm_trace_enabled(path0))
            {
                write_serial_fmt("[shm-trace] open-create task=%s path=%s flags=0x%llx mode=0%llo ret=%d\n",
                                 trace_task_name(),
                                 path0,
                                 (unsigned long long)flags,
                                 (unsigned long long)mode,
                                 create_ret);
            }
            node = vfs_open(normalized_path);
            if (node == NULL)
                goto err;
            else {
                created = true;
                stamp_node_owner(node);
                pcb_t process = get_current_task()->parent_group;
                uint64_t create_mode = mode & ~(process != NULL ? process->umask : 0);
                if ((create_mode & 07777) != 0) node->mode = (uint16_t)(create_mode & 07777);
                goto next;
            }
        }
        else
        err:
            free(normalized_path);
        if (path_shm_trace_enabled(path0))
        {
            write_serial_fmt("[shm-trace] open task=%s path=%s flags=0x%llx mode=0%llo ret=-ENOENT\n",
                             trace_task_name(),
                             path0,
                             (unsigned long long)flags,
                             (unsigned long long)mode);
        }
        if (trace_udev_path(path0))
            write_serial_fmt("[udev-trace] sys:open fail path=%s ret=-ENOENT\n", path0 != NULL ? path0 : "(null)");
        return SYSCALL_FAULT_(ENOENT);
    }
next:
    vfs_update(node);
    trace_udev_node("open-after-update", path0, node, 0);
    if ((node->type & (file_block | file_stream | file_fbdev | file_keyboard | file_mouse | file_pipe | file_socket |
                       file_epoll | file_ptmx | file_pts | file_proxy | file_anon)) &&
        node->handle == NULL)
    {
        trace_udev_node("open-enodev", path0, node, -ENODEV);
        vfs_close(node);
        free(normalized_path);
        return SYSCALL_FAULT_(ENODEV);
    }
    if ((flags & O_TRUNC) && !(node->type & file_dir))
    {
        if (vfs_resize(node, 0) != VFS_STATUS_SUCCESS)
        {
            trace_udev_node("open-trunc-fail", path0, node, -EIO);
            vfs_close(node);
            free(normalized_path);
            return SYSCALL_FAULT_(EIO);
        }
    }
    if ((flags & O_CREAT) && (flags & O_EXCL) && !created)
    {
        if (path_shm_trace_enabled(path0))
        {
            write_serial_fmt("[shm-trace] open task=%s path=%s flags=0x%llx mode=0%llo ret=-EEXIST\n",
                             trace_task_name(),
                             path0,
                             (unsigned long long)flags,
                             (unsigned long long)mode);
        }
        vfs_close(node);
        free(normalized_path);
        return SYSCALL_FAULT_(EEXIST);
    }
    fd_file_handle *fd_handle = (fd_file_handle *)calloc(1, sizeof(fd_file_handle));
    // not_null_assets(fd_handle, "sys_open: null alloc fd");
    fd_handle->offset = flags & O_APPEND ? node->size : 0;
    fd_handle->node   = node;
    fd_handle->flags  = flags;
    fd_handle->node->flags = flags;
    int index         = (int)queue_enqueue_lowest(get_current_task()->parent_group->file_open, fd_handle);
    fd_handle->fd     = index;
    if (index == -1)
    {
        write_serial_fmt("sys_open: open %s failed.\n", normalized_path);
        trace_udev_node("open-fd-fail", path0, node, -ENOENT);
        vfs_close(node);
        free(fd_handle);
        free(normalized_path);
        return SYSCALL_FAULT_(ENOENT);
    }
    trace_udev_node("open-ok", path0, node, index);
    if (path_shm_trace_enabled(path0))
    {
        write_serial_fmt("[shm-trace] open task=%s path=%s flags=0x%llx mode=0%llo fd=%d created=%d node=%p type=0x%x fsid=%u handle=%p size=%llu\n",
                         trace_task_name(),
                         path0,
                         (unsigned long long)flags,
                         (unsigned long long)mode,
                         index,
                         created ? 1 : 0,
                         node,
                         node->type,
                         node->fsid,
                         node->handle,
                         (unsigned long long)node->size);
    }
    free(normalized_path);
    return index;
}

sys_(open, char *path0, uint64_t flags, uint64_t mode)
{
    if (unlikely(path0 == NULL)) return SYSCALL_FAULT_(EINVAL);

    char *kpath = NULL;
    int ret = copy_string_from_user(&kpath, path0, USER_PATH_MAX);
    if (ret < 0) return SYSCALL_FAULT_((int)-ret);

    char *resolved = vfs_cwd_path_build(kpath);
    free(kpath);
    if (resolved == NULL) return SYSCALL_FAULT_(ENOMEM);

    uint64_t open_ret = open_kernel_path(resolved, flags, mode);
    free(resolved);
    return open_ret;
}

sys_(close, int fd)
{
    if (unlikely(fd < 0)) return SYSCALL_FAULT_(EINVAL);
    pcb_t process = get_current_task()->parent_group;
    fd_file_handle *handle = (fd_file_handle *)queue_remove_at(process->file_open, fd);
    if (handle == NULL) return SYSCALL_FAULT_(EBADF);
    if (trace_ptyxis_task() && handle->node != NULL && (handle->node->type & (file_ptmx | file_pts)))
        write_serial_fmt("[DEBUG-ptyxis] close fd=%d node=%p type=0x%x handle=%p ref=%u\n",
                         fd, handle->node, handle->node->type, handle->node->handle, handle->node->refcount);
    char *close_path = handle->node != NULL ? vfs_get_fullpath(handle->node) : NULL;
    bool trace_close_done = trace_udev_path(close_path);
    trace_udev_fd_result("close", fd, handle, 0, 0, 0);
    if (trace_close_done)
    {
        fd_file_handle *after_remove = (fd_file_handle *)queue_get(process->file_open, fd);
        write_serial_fmt("[udev-trace] sys:close-removed task=%s pid=%llu tid=%llu fd=%d after=%p queue=%p size=%llu\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         process != NULL ? (unsigned long long)process->pid : 0ULL,
                         get_current_task() != NULL ? (unsigned long long)get_current_task()->tid : 0ULL,
                         fd,
                         after_remove,
                         process != NULL ? process->file_open : NULL,
                         process != NULL && process->file_open != NULL ? (unsigned long long)process->file_open->size : 0ULL);
    }
    vfs_close(handle->node);
    if (trace_close_done)
        write_serial_fmt("[udev-trace] sys:close-done task=%s fd=%d path=%s\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         fd,
                         close_path != NULL ? close_path : "(null)");
    free(close_path);
    free(handle);
    return 0;
}

sys_(close_range, uint32_t first, uint32_t last, uint32_t flags)
{
    if ((flags & ~(CLOSE_RANGE_UNSHARE | CLOSE_RANGE_CLOEXEC)) != 0) return SYSCALL_FAULT_(EINVAL);
    if ((flags & CLOSE_RANGE_UNSHARE) != 0) return SYSCALL_FAULT_(ENOSYS);
    if (first > last) return SYSCALL_FAULT_(EINVAL);

    pcb_t process = get_current_task()->parent_group;
    if (process == NULL || process->file_open == NULL) return SYSCALL_FAULT_(EBADF);

    const bool cloexec = (flags & CLOSE_RANGE_CLOEXEC) != 0;
    lock_queue *queue = process->file_open;
    size_t count = 0;

    spin_lock(&queue->lock);
    for (lock_node *node = queue->head; node != NULL; node = node->next)
    {
        if (node->index >= first && node->index <= last) count++;
    }

    size_t *fds = NULL;
    if (count != 0)
    {
        fds = (size_t *)malloc(sizeof(size_t) * count);
        if (fds == NULL)
        {
            spin_unlock(&queue->lock);
            return SYSCALL_FAULT_(ENOMEM);
        }

        size_t i = 0;
        for (lock_node *node = queue->head; node != NULL; node = node->next)
        {
            if (node->index >= first && node->index <= last) fds[i++] = node->index;
        }
    }
    spin_unlock(&queue->lock);

    for (size_t i = 0; i < count; i++)
    {
        fd_file_handle *handle = (fd_file_handle *)queue_get(queue, fds[i]);
        if (handle == NULL) continue;

        if (cloexec)
        {
            handle->flags |= O_CLOEXEC;
            continue;
        }

        handle = (fd_file_handle *)queue_remove_at(queue, fds[i]);
        if (handle != NULL)
        {
            vfs_close(handle->node);
            free(handle);
        }
    }

    free(fds);
    return 0;
}

sys_(write, int fd, uint8_t *buffer, size_t size)
{
    pcb_t process = get_current_task()->parent_group;
    if (process != NULL && process->linux_abi)
    {
        // write_serial_fmt("[busybox-debug] sys_write fd=%d size=%llu\n", fd, (unsigned long long)size);
    }
    if (unlikely(fd < 0 || (buffer == NULL && size > 0))) return SYSCALL_FAULT_(EINVAL);
    if (fd == 2) mirror_linux_output_to_serial("stderr", buffer, size);
    else if (fd == 1 && trace_xbps_task()) mirror_linux_output_to_serial("stdout", buffer, size);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (!handle)
    {
        trace_udev_fd_result("write-badfd", fd, NULL, size, 0, -EBADF);
        return SYSCALL_FAULT_(EBADF);
    }
    if (handle->node->type & file_socket)
    {
        int64_t ret = write_from_user_buffer(handle, buffer, size, true);
        trace_udev_fd_result("write-socket", fd, handle, size, 0, ret);
        if (ret < 0) return SYSCALL_FAULT_((int)-ret);
        return (uint64_t)ret;
    }
    int64_t ret = write_from_user_buffer(handle, buffer, size, false);
    trace_udev_fd_result("write", fd, handle, size, 0, ret);
    if (ret < 0) return SYSCALL_FAULT_((int)-ret);
    return (uint64_t)ret;
}

sys_(read, int fd, uint8_t *buffer, size_t size)
{
    pcb_t process = get_current_task()->parent_group;
    if (process != NULL && process->linux_abi)
    {
        // write_serial_fmt("[busybox-debug] sys_read fd=%d size=%llu\n", fd, (unsigned long long)size);
    }
    if (unlikely(fd < 0 || buffer == NULL)) return SYSCALL_FAULT_(EINVAL);
    if (unlikely(size == 0)) return 0;
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (!handle)
    {
        trace_udev_fd_result("read-badfd", fd, NULL, size, 0, -EBADF);
        return SYSCALL_FAULT_(EBADF);
    }
    if (handle->node->type & file_socket)
    {
        int64_t ret = read_to_user_buffer(handle, buffer, size, true, 0, false);
        if (ret < 0 && ret != -EWOULDBLOCK && ret != -EAGAIN)
            trace_udev_fd_result("read-socket-error", fd, handle, size, 0, ret);
        return ret < 0 ? SYSCALL_FAULT_((int)-ret) : (uint64_t)ret;
    }
    if (handle->node->type & file_pipe)
    {
        vfs_update(handle->node);
        if (handle->node->size == 0 && handle->flags & O_NONBLOCK)
        {
            pipe_specific_t *spec = (pipe_specific_t *)handle->node->handle;
            pipe_info_t *pipe = spec != NULL ? spec->info : NULL;
            if (pipe == NULL || pipe->write_fds != 0)
            {
                return SYSCALL_FAULT_(EWOULDBLOCK);
            }
        }
        int64_t ret = pipe_read_to_user_buffer(handle, buffer, size);
        if (ret < 0 && ret != -EWOULDBLOCK && ret != -EAGAIN)
            trace_udev_fd_result("read-pipe-error", fd, handle, size, 0, ret);
        return ret < 0 ? SYSCALL_FAULT_((int)-ret) : (uint64_t)ret;
    }
    if (handle->node->type & file_pipe && handle->node->size == 0 && handle->flags & O_NONBLOCK)
    {
        return SYSCALL_FAULT_(EWOULDBLOCK);
    }
    bool use_offset = sys_fd_uses_offset(handle);
    if (use_offset && handle->node->size != (uint64_t)-1)
    {
        if (handle->offset >= handle->node->size)
        {
            if (handle->node->type & file_pipe) { goto pipe; }
            return 0;
        }
    }
read:;
    {
        int64_t read_ret = read_to_user_buffer(handle, buffer, size, false, use_offset ? handle->offset : 0, true);
        if (read_ret < 0 && read_ret != -EWOULDBLOCK && read_ret != -EAGAIN)
            trace_udev_fd_result("read-error", fd, handle, size, 0, read_ret);
        return read_ret < 0 ? SYSCALL_FAULT_((int)-read_ret) : (uint64_t)read_ret;
    }
pipe:;
    while (handle->offset >= handle->node->size)
    {
        vfs_update(handle->node);
        scheduler_yield();
    }
    goto read;
}

sys_(sendto, int fd, const void *buffer, size_t size, uint64_t flags, const struct sockaddr *addr, socklen_t addrlen)
{
    if (fd < 0 || (buffer == NULL && size > 0)) return SYSCALL_FAULT_(EINVAL);
    if (addr != NULL && (addrlen < SOCKET_ADDR_MIN || addrlen > SOCKET_ADDR_MAX))
        return SYSCALL_FAULT_(EINVAL);

    page_directory_t *pagedir = current_user_pagedir();
    if (pagedir == NULL) return SYSCALL_FAULT_(EFAULT);

    socket_addr_storage kaddr;
    const struct sockaddr *kaddr_ptr = NULL;
    if (addr != NULL)
    {
        memset(&kaddr, 0, sizeof(kaddr));
        if (!copy_from_user_pagedir(pagedir, &kaddr, addr, addrlen)) return SYSCALL_FAULT_(EFAULT);
        kaddr_ptr = (const struct sockaddr *)&kaddr;
    }
    trace_udev_sockaddr("sendto", kaddr_ptr, addrlen);

    if (size == 0)
    {
        ssize_t ret = socket_sendto(fd, NULL, 0, flags, kaddr_ptr, addrlen);
        fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
        trace_udev_fd_result("sendto", fd, handle, 0, flags, ret);
        return ret < 0 ? SYSCALL_FAULT_((int)-ret) : (uint64_t)ret;
    }

    size_t bounce_bytes = MIN(size, USER_IO_BOUNCE_BYTES);
    uint8_t *bounce = (uint8_t *)malloc(bounce_bytes);
    if (bounce == NULL) return SYSCALL_FAULT_(ENOMEM);

    size_t total = 0;
    while (total < size)
    {
        size_t chunk = MIN(size - total, bounce_bytes);
        if (!copy_from_user_pagedir(pagedir, bounce, (const uint8_t *)buffer + total, chunk))
        {
            free(bounce);
            return total > 0 ? total : SYSCALL_FAULT_(EFAULT);
        }

        ssize_t ret = socket_sendto(fd, bounce, chunk, flags, kaddr_ptr, addrlen);
        fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
        trace_udev_fd_result("sendto", fd, handle, chunk, flags, ret);
        if (ret < 0)
        {
            free(bounce);
            return total > 0 ? total : SYSCALL_FAULT_((int)-ret);
        }
        total += (size_t)ret;
        if ((size_t)ret < chunk) break;
    }

    free(bounce);
    return total;
}

sys_(recvfrom, int fd, void *buffer, size_t size, uint64_t flags, struct sockaddr *addr, socklen_t *addrlen)
{
    if (fd < 0 || (buffer == NULL && size > 0)) return SYSCALL_FAULT_(EINVAL);
    if (addr != NULL && addrlen == NULL) return SYSCALL_FAULT_(EINVAL);

    page_directory_t *pagedir = current_user_pagedir();
    if (pagedir == NULL) return SYSCALL_FAULT_(EFAULT);

    socket_addr_storage kaddr;
    socklen_t kaddrlen = sizeof(kaddr);
    socklen_t user_addr_capacity = 0;
    if (addrlen != NULL && !copy_from_user_pagedir(pagedir, &kaddrlen, addrlen, sizeof(kaddrlen)))
        return SYSCALL_FAULT_(EFAULT);
    user_addr_capacity = kaddrlen;
    if (kaddrlen > sizeof(kaddr)) kaddrlen = sizeof(kaddr);
    memset(&kaddr, 0, sizeof(kaddr));

    if (size == 0)
    {
        ssize_t ret = socket_recvfrom(fd, NULL, 0, flags,
                                      addr != NULL ? (struct sockaddr *)&kaddr : NULL,
                                      addrlen != NULL ? &kaddrlen : NULL);
        fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
        trace_udev_fd_result("recvfrom", fd, handle, 0, flags, ret);
        if (ret >= 0) trace_udev_sockaddr("recvfrom", addr != NULL ? (const struct sockaddr *)&kaddr : NULL, kaddrlen);
        if (ret < 0) return SYSCALL_FAULT_((int)-ret);

        if (addr != NULL)
        {
            socklen_t copy_len = MIN(user_addr_capacity, kaddrlen);
            if (copy_len > 0 && !copy_to_user_pagedir(pagedir, addr, &kaddr, copy_len)) return SYSCALL_FAULT_(EFAULT);
        }
        if (addrlen != NULL && !copy_to_user_pagedir(pagedir, addrlen, &kaddrlen, sizeof(kaddrlen)))
            return SYSCALL_FAULT_(EFAULT);
        return (uint64_t)ret;
    }

    size_t bounce_bytes = MIN(size, USER_IO_BOUNCE_BYTES);
    uint8_t *bounce = (uint8_t *)malloc(bounce_bytes);
    if (bounce == NULL) return SYSCALL_FAULT_(ENOMEM);

    ssize_t ret = socket_recvfrom(fd, bounce, bounce_bytes, flags,
                                  addr != NULL ? (struct sockaddr *)&kaddr : NULL,
                                  addrlen != NULL ? &kaddrlen : NULL);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    trace_udev_fd_result("recvfrom", fd, handle, bounce_bytes, flags, ret);
    if (ret >= 0) trace_udev_sockaddr("recvfrom", addr != NULL ? (const struct sockaddr *)&kaddr : NULL, kaddrlen);
    if (ret < 0)
    {
        free(bounce);
        return SYSCALL_FAULT_((int)-ret);
    }

    if (!copy_to_user_pagedir(pagedir, buffer, bounce, (size_t)ret))
    {
        free(bounce);
        return SYSCALL_FAULT_(EFAULT);
    }
    free(bounce);

    if (addr != NULL)
    {
        socklen_t copy_len = MIN(user_addr_capacity, kaddrlen);
        if (copy_len > 0 && !copy_to_user_pagedir(pagedir, addr, &kaddr, copy_len)) return SYSCALL_FAULT_(EFAULT);
    }
    if (addrlen != NULL && !copy_to_user_pagedir(pagedir, addrlen, &kaddrlen, sizeof(kaddrlen)))
        return SYSCALL_FAULT_(EFAULT);
    return (uint64_t)ret;
}

sys_(sendmsg, int fd, const struct msghdr *msg, uint64_t flags)
{
    if (fd < 0 || msg == NULL) return SYSCALL_FAULT_(EINVAL);

    page_directory_t *pagedir = current_user_pagedir();
    if (pagedir == NULL) return SYSCALL_FAULT_(EFAULT);

    struct msghdr kmsg;
    if (!copy_from_user_pagedir(pagedir, &kmsg, msg, sizeof(kmsg))) return SYSCALL_FAULT_(EFAULT);
    if (kmsg.msg_iovlen > USER_IOV_MAX) return SYSCALL_FAULT_(EINVAL);
    if (kmsg.msg_iovlen > 0 && kmsg.msg_iov == NULL) return SYSCALL_FAULT_(EINVAL);
    if (kmsg.msg_name != NULL &&
        (kmsg.msg_namelen < SOCKET_ADDR_MIN || kmsg.msg_namelen > SOCKET_ADDR_MAX))
        return SYSCALL_FAULT_(EINVAL);

    void *socket_impl = NULL;
    socket_provider_t socket_provider = {};
    bool is_unix_socket = socketfs_get_socket_impl(fd, &socket_impl, &socket_provider) == 0 &&
                          socket_provider.sendto == unix_sendto;

    socket_addr_storage kaddr;
    const struct sockaddr *kaddr_ptr = NULL;
    if (kmsg.msg_name != NULL)
    {
        memset(&kaddr, 0, sizeof(kaddr));
        if (!copy_from_user_pagedir(pagedir, &kaddr, kmsg.msg_name, kmsg.msg_namelen))
            return SYSCALL_FAULT_(EFAULT);
        kaddr_ptr = (const struct sockaddr *)&kaddr;
    }
    trace_udev_sockaddr("sendmsg", kaddr_ptr, kmsg.msg_namelen);

    size_t iov_bytes = 0;
    if (!checked_mul_size(kmsg.msg_iovlen, sizeof(struct iovec), &iov_bytes)) return SYSCALL_FAULT_(EINVAL);
    struct iovec *kiov = NULL;
    if (iov_bytes > 0)
    {
        kiov = (struct iovec *)malloc(iov_bytes);
        if (kiov == NULL) return SYSCALL_FAULT_(ENOMEM);
        if (!copy_from_user_pagedir(pagedir, kiov, kmsg.msg_iov, iov_bytes))
        {
            free(kiov);
            return SYSCALL_FAULT_(EFAULT);
        }
    }

    uint8_t *bounce = (uint8_t *)malloc(USER_IO_BOUNCE_BYTES);
    if (bounce == NULL && kmsg.msg_iovlen > 0)
    {
        free(kiov);
        return SYSCALL_FAULT_(ENOMEM);
    }

    if (is_unix_socket)
    {
        size_t total_len = 0;
        for (size_t i = 0; i < kmsg.msg_iovlen; i++)
        {
            if (!checked_add_size(total_len, kiov[i].iov_len, &total_len))
            {
                free(bounce);
                free(kiov);
                return SYSCALL_FAULT_(EINVAL);
            }
        }

        uint8_t *buffer = NULL;
        if (total_len > 0)
        {
            buffer = (uint8_t *)malloc(total_len);
            if (buffer == NULL)
            {
                free(bounce);
                free(kiov);
                return SYSCALL_FAULT_(ENOMEM);
            }
        }

        size_t copied = 0;
        for (size_t i = 0; i < kmsg.msg_iovlen; i++)
        {
            if (kiov[i].iov_len == 0) continue;
            if (!copy_from_user_pagedir(pagedir, buffer + copied, kiov[i].iov_base, kiov[i].iov_len))
            {
                free(buffer);
                free(bounce);
                free(kiov);
                return SYSCALL_FAULT_(EFAULT);
            }
            copied += kiov[i].iov_len;
        }

        int ancillary_error = 0;
        size_t fd_count = 0;
        struct ucred explicit_cred = {};
        bool has_explicit_cred = false;
        fd_file_handle **rights = unix_msg_copy_rights_from_user(pagedir, &kmsg, &fd_count, &ancillary_error,
                                                                 &explicit_cred, &has_explicit_cred);
        if (ancillary_error < 0)
        {
            free(buffer);
            free(bounce);
            free(kiov);
            return SYSCALL_FAULT_(-ancillary_error);
        }

        ssize_t ret = unix_sendmsg_kernel(socket_impl, buffer, total_len, flags, kaddr_ptr, kmsg.msg_namelen,
                                          rights, fd_count, &explicit_cred, has_explicit_cred);
        fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
        trace_udev_fd_result("sendmsg-unix", fd, handle, total_len, flags, ret);
        free(buffer);
        free(bounce);
        free(kiov);
        return ret < 0 ? SYSCALL_FAULT_((int)-ret) : (uint64_t)ret;
    }

    size_t total = 0;
    for (size_t i = 0; i < kmsg.msg_iovlen; i++)
    {
        const uint8_t *base = (const uint8_t *)kiov[i].iov_base;
        size_t len = kiov[i].iov_len;
        if (base == NULL && len > 0)
        {
            free(bounce);
            free(kiov);
            return total > 0 ? total : SYSCALL_FAULT_(EFAULT);
        }
        size_t done = 0;
        while (done < len)
        {
            size_t chunk = MIN(len - done, USER_IO_BOUNCE_BYTES);
            if (!copy_from_user_pagedir(pagedir, bounce, base + done, chunk))
            {
                free(bounce);
                free(kiov);
                return total > 0 ? total : SYSCALL_FAULT_(EFAULT);
            }
            ssize_t ret = socket_sendto(fd, bounce, chunk, flags, kaddr_ptr, kmsg.msg_namelen);
            fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
            trace_udev_fd_result("sendmsg", fd, handle, chunk, flags, ret);
            if (ret < 0)
            {
                free(bounce);
                free(kiov);
                return total > 0 ? total : SYSCALL_FAULT_((int)-ret);
            }
            total += (size_t)ret;
            done += (size_t)ret;
            if ((size_t)ret < chunk) goto out;
        }
    }

out:
    free(bounce);
    free(kiov);
    return total;
}

sys_(sendmmsg, int fd, struct mmsghdr *mmsg, uint32_t vlen, uint64_t flags)
{
    if (fd < 0 || mmsg == NULL) return SYSCALL_FAULT_(EINVAL);
    if (vlen == 0) return 0;
    if (vlen > USER_IOV_MAX) return SYSCALL_FAULT_(EINVAL);

    page_directory_t *pagedir = current_user_pagedir();
    if (pagedir == NULL) return SYSCALL_FAULT_(EFAULT);

    uint32_t sent = 0;
    for (uint32_t i = 0; i < vlen; i++)
    {
        struct mmsghdr *user_entry = mmsg + i;
        struct mmsghdr kentry;
        if (!copy_from_user_pagedir(pagedir, &kentry, user_entry, sizeof(kentry)))
            return sent > 0 ? sent : SYSCALL_FAULT_(EFAULT);

        uint64_t ret = sys_sendmsg(fd, &user_entry->msg_hdr, flags, 0, 0, 0, regs);
        if ((int64_t)ret < 0) return sent > 0 ? sent : ret;
        if (ret > UINT32_MAX) ret = UINT32_MAX;

        kentry.msg_len = (uint32_t)ret;
        if (!copy_to_user_pagedir(pagedir, &user_entry->msg_len, &kentry.msg_len, sizeof(kentry.msg_len)))
            return sent > 0 ? sent : SYSCALL_FAULT_(EFAULT);

        sent++;
    }

    return sent;
}

sys_(recvmsg, int fd, struct msghdr *msg, uint64_t flags)
{
    if (fd < 0 || msg == NULL) return SYSCALL_FAULT_(EINVAL);

    page_directory_t *pagedir = current_user_pagedir();
    if (pagedir == NULL) return SYSCALL_FAULT_(EFAULT);

    struct msghdr kmsg;
    if (!copy_from_user_pagedir(pagedir, &kmsg, msg, sizeof(kmsg))) return SYSCALL_FAULT_(EFAULT);
    if (kmsg.msg_iovlen > USER_IOV_MAX) return SYSCALL_FAULT_(EINVAL);
    if (kmsg.msg_iovlen > 0 && kmsg.msg_iov == NULL) return SYSCALL_FAULT_(EINVAL);

    size_t iov_bytes = 0;
    if (!checked_mul_size(kmsg.msg_iovlen, sizeof(struct iovec), &iov_bytes)) return SYSCALL_FAULT_(EINVAL);
    struct iovec *kiov = NULL;
    if (iov_bytes > 0)
    {
        kiov = (struct iovec *)malloc(iov_bytes);
        if (kiov == NULL) return SYSCALL_FAULT_(ENOMEM);
        if (!copy_from_user_pagedir(pagedir, kiov, kmsg.msg_iov, iov_bytes))
        {
            free(kiov);
            return SYSCALL_FAULT_(EFAULT);
        }
    }

    socket_addr_storage kaddr;
    socklen_t kaddrlen = sizeof(kaddr);
    socklen_t user_addr_capacity = kmsg.msg_namelen;
    memset(&kaddr, 0, sizeof(kaddr));

    void *socket_impl = NULL;
    socket_provider_t socket_provider = {};
    bool is_unix_socket = socketfs_get_socket_impl(fd, &socket_impl, &socket_provider) == 0 &&
                          socket_provider.recvfrom == unix_recvfrom;

    uint8_t *bounce = (uint8_t *)malloc(USER_IO_BOUNCE_BYTES);
    if (bounce == NULL && kmsg.msg_iovlen > 0)
    {
        free(kiov);
        return SYSCALL_FAULT_(ENOMEM);
    }

    if (is_unix_socket)
    {
        size_t total_len = 0;
        for (size_t i = 0; i < kmsg.msg_iovlen; i++)
        {
            if (!checked_add_size(total_len, kiov[i].iov_len, &total_len))
            {
                free(bounce);
                free(kiov);
                return SYSCALL_FAULT_(EINVAL);
            }
        }

        uint8_t *buffer = NULL;
        if (total_len > 0)
        {
            buffer = (uint8_t *)malloc(total_len);
            if (buffer == NULL)
            {
                free(bounce);
                free(kiov);
                return SYSCALL_FAULT_(ENOMEM);
            }
        }

        fd_file_handle **received_rights = NULL;
        size_t received_fd_count = 0;
        struct ucred received_cred = {};
        bool received_has_cred = false;
        ssize_t ret = unix_recvmsg_kernel(socket_impl, buffer, total_len, flags,
                                          kmsg.msg_name != NULL ? (struct sockaddr *)&kaddr : NULL,
                                          kmsg.msg_name != NULL ? &kaddrlen : NULL,
                                          &received_rights, &received_fd_count,
                                          &received_cred, &received_has_cred);
        fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
        trace_udev_fd_result("recvmsg-unix", fd, handle, total_len, flags, ret);
        if (ret >= 0)
            trace_udev_sockaddr("recvmsg-unix", kmsg.msg_name != NULL ? (const struct sockaddr *)&kaddr : NULL,
                                kaddrlen);
        if (ret < 0)
        {
            free(buffer);
            free(bounce);
            free(kiov);
            return SYSCALL_FAULT_((int)-ret);
        }

        size_t copied = 0;
        size_t remaining = (size_t)ret;
        for (size_t i = 0; i < kmsg.msg_iovlen && remaining > 0; i++)
        {
            size_t chunk = MIN(kiov[i].iov_len, remaining);
            if (chunk > 0 && !copy_to_user_pagedir(pagedir, kiov[i].iov_base, buffer + copied, chunk))
            {
                free(buffer);
                free(bounce);
                free(kiov);
                unix_msg_release_rights(received_rights, received_fd_count);
                return SYSCALL_FAULT_(EFAULT);
            }
            copied += chunk;
            remaining -= chunk;
        }
        free(buffer);
        free(bounce);
        free(kiov);

        if (kmsg.msg_name != NULL)
        {
            socklen_t copy_len = MIN(user_addr_capacity, kaddrlen);
            if (copy_len > 0 && !copy_to_user_pagedir(pagedir, kmsg.msg_name, &kaddr, copy_len))
            {
                unix_msg_release_rights(received_rights, received_fd_count);
                return SYSCALL_FAULT_(EFAULT);
            }
            kmsg.msg_namelen = kaddrlen;
        }
        else
        {
            kmsg.msg_namelen = 0;
        }

        int install_ret = unix_msg_install_ancillary_to_user(pagedir, msg, &kmsg,
                                                             received_rights, received_fd_count, flags,
                                                             &received_cred, received_has_cred);
        if (install_ret < 0) return SYSCALL_FAULT_(-install_ret);
        if (!copy_to_user_pagedir(pagedir, msg, &kmsg, sizeof(kmsg))) return SYSCALL_FAULT_(EFAULT);
        return (uint64_t)ret;
    }

    size_t total = 0;
    bool got_packet = false;
    for (size_t i = 0; i < kmsg.msg_iovlen; i++)
    {
        uint8_t *base = (uint8_t *)kiov[i].iov_base;
        size_t len = kiov[i].iov_len;
        if (base == NULL && len > 0)
        {
            free(bounce);
            free(kiov);
            return total > 0 ? total : SYSCALL_FAULT_(EFAULT);
        }
        size_t done = 0;
        while (done < len)
        {
            size_t chunk = MIN(len - done, USER_IO_BOUNCE_BYTES);
            socklen_t recv_addrlen = sizeof(kaddr);
            ssize_t ret = socket_recvfrom(fd, bounce, chunk, flags,
                                          kmsg.msg_name != NULL ? (struct sockaddr *)&kaddr : NULL,
                                          kmsg.msg_name != NULL ? &recv_addrlen : NULL);
            fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
            trace_udev_fd_result("recvmsg", fd, handle, chunk, flags, ret);
            if (ret >= 0)
                trace_udev_sockaddr("recvmsg", kmsg.msg_name != NULL ? (const struct sockaddr *)&kaddr : NULL,
                                    recv_addrlen);
            if (ret < 0)
            {
                free(bounce);
                free(kiov);
                return total > 0 ? total : SYSCALL_FAULT_((int)-ret);
            }
            got_packet = true;
            if (kmsg.msg_name != NULL) kaddrlen = recv_addrlen;
            if (!copy_to_user_pagedir(pagedir, base + done, bounce, (size_t)ret))
            {
                free(bounce);
                free(kiov);
                return SYSCALL_FAULT_(EFAULT);
            }
            total += (size_t)ret;
            done += (size_t)ret;
            if ((size_t)ret < chunk) goto recv_out;
        }
    }

recv_out:
    free(bounce);
    free(kiov);

    if (kmsg.msg_name != NULL && got_packet)
    {
        socklen_t copy_len = MIN(user_addr_capacity, kaddrlen);
        if (copy_len > 0 && !copy_to_user_pagedir(pagedir, kmsg.msg_name, &kaddr, copy_len))
            return SYSCALL_FAULT_(EFAULT);
        kmsg.msg_namelen = kaddrlen;
    }
    else
    {
        kmsg.msg_namelen = 0;
    }
    if (got_packet && kmsg.msg_control != NULL && kmsg.msg_controllen >= CMSG_SPACE(sizeof(struct ucred)))
    {
        uint8_t control[CMSG_SPACE(sizeof(struct ucred))];
        memset(control, 0, sizeof(control));
        struct msghdr control_msg = {};
        control_msg.msg_control = control;
        control_msg.msg_controllen = sizeof(control);
        struct cmsghdr *cmsg = CMSG_FIRSTHDR(&control_msg);
        if (cmsg != NULL)
        {
            struct ucred cred = {};
            cred.pid = 0;
            cred.uid = 0;
            cred.gid = 0;
            cmsg->cmsg_level = SOL_SOCKET;
            cmsg->cmsg_type = SCM_CREDENTIALS;
            cmsg->cmsg_len = CMSG_LEN(sizeof(cred));
            memcpy(CMSG_DATA(cmsg), &cred, sizeof(cred));
            if (!copy_to_user_pagedir(pagedir, kmsg.msg_control, control, sizeof(control)))
                return SYSCALL_FAULT_(EFAULT);
            kmsg.msg_controllen = sizeof(control);
        }
        else
        {
            kmsg.msg_controllen = 0;
        }
    }
    else
    {
        kmsg.msg_controllen = 0;
    }
    kmsg.msg_flags = 0;
    if (!copy_to_user_pagedir(pagedir, msg, &kmsg, sizeof(kmsg))) return SYSCALL_FAULT_(EFAULT);
    return total;
}

sys_(setsockopt, int fd, int level, int optname, const void *optval, socklen_t optlen)
{
    if (fd < 0) return SYSCALL_FAULT_(EBADF);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL) return SYSCALL_FAULT_(EBADF);
    if (!(handle->node->type & file_socket)) return SYSCALL_FAULT_(ENOTSOCK);
    if (optlen != 0 && optval == NULL) return SYSCALL_FAULT_(EFAULT);
    if (optlen > 4096) return SYSCALL_FAULT_(EINVAL);
    if (optlen != 0 && !user_range_mapped(current_user_pagedir(), optval, optlen)) return SYSCALL_FAULT_(EFAULT);

    void *koptval = NULL;
    if (optlen != 0)
    {
        koptval = malloc(optlen);
        if (koptval == NULL) return SYSCALL_FAULT_(ENOMEM);
        if (!copy_from_user_pagedir(current_user_pagedir(), koptval, optval, optlen))
        {
            free(koptval);
            return SYSCALL_FAULT_(EFAULT);
        }
    }

    int ret = socket_setsockopt(fd, level, optname, koptval, optlen);
    trace_udev_fd_result("setsockopt", fd, handle, ((uint64_t)(uint32_t)level << 32) | (uint32_t)optname, optlen, ret);
    free(koptval);
    return ret < 0 ? SYSCALL_FAULT_(-ret) : 0;
}

sys_(getsockopt, int fd, int level, int optname, void *optval, socklen_t *optlen)
{
    if (fd < 0) return SYSCALL_FAULT_(EBADF);
    if (optval == NULL || optlen == NULL) return SYSCALL_FAULT_(EFAULT);

    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL) return SYSCALL_FAULT_(EBADF);
    if (!(handle->node->type & file_socket)) return SYSCALL_FAULT_(ENOTSOCK);

    page_directory_t *pagedir = current_user_pagedir();
    socklen_t koptlen = 0;
    if (!copy_from_user_pagedir(pagedir, &koptlen, optlen, sizeof(koptlen))) return SYSCALL_FAULT_(EFAULT);

    if (koptlen < 4) return SYSCALL_FAULT_(EINVAL);
    if (koptlen > 256) koptlen = 256;

    uint8_t *kbuf = (uint8_t *)calloc(1, koptlen);
    if (kbuf == NULL) return SYSCALL_FAULT_(ENOMEM);

    int sock_ret = socket_getsockopt(fd, level, optname, kbuf, &koptlen);
    trace_udev_fd_result("getsockopt", fd, handle, ((uint64_t)(uint32_t)level << 32) | (uint32_t)optname, koptlen,
                         sock_ret);
    if (sock_ret < 0) { free(kbuf); return SYSCALL_FAULT_(-sock_ret); }

    if (!copy_to_user_pagedir(pagedir, optval, kbuf, koptlen)) { free(kbuf); return SYSCALL_FAULT_(EFAULT); }
    if (!copy_to_user_pagedir(pagedir, optlen, &koptlen, sizeof(koptlen))) { free(kbuf); return SYSCALL_FAULT_(EFAULT); }
    free(kbuf);
    return 0;
}

static uint64_t socket_name_to_user(int fd, struct sockaddr *addr, socklen_t *addrlen, bool peer)
{
    if (fd < 0) return SYSCALL_FAULT_(EBADF);
    if (addrlen == NULL) return SYSCALL_FAULT_(EFAULT);

    page_directory_t *pagedir = current_user_pagedir();
    socklen_t user_addr_capacity = 0;
    if (!copy_from_user_pagedir(pagedir, &user_addr_capacity, addrlen, sizeof(user_addr_capacity)))
        return SYSCALL_FAULT_(EFAULT);

    socket_addr_storage kaddr;
    memset(&kaddr, 0, sizeof(kaddr));
    socklen_t kaddrlen = MIN(user_addr_capacity, (socklen_t)sizeof(kaddr));

    int ret = peer ? socket_getpeername(fd, (struct sockaddr *)&kaddr, &kaddrlen)
                   : socket_getsockname(fd, (struct sockaddr *)&kaddr, &kaddrlen);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    trace_udev_fd_result(peer ? "getpeername" : "getsockname", fd, handle, user_addr_capacity, 0, ret);
    if (ret >= 0) trace_udev_sockaddr(peer ? "getpeername" : "getsockname", (const struct sockaddr *)&kaddr, kaddrlen);
    if (ret < 0) return SYSCALL_FAULT_(-ret);

    if (addr != NULL)
    {
        socklen_t copy_len = MIN(user_addr_capacity, kaddrlen);
        if (copy_len > 0 && !copy_to_user_pagedir(pagedir, addr, &kaddr, copy_len)) return SYSCALL_FAULT_(EFAULT);
    }
    if (!copy_to_user_pagedir(pagedir, addrlen, &kaddrlen, sizeof(kaddrlen))) return SYSCALL_FAULT_(EFAULT);
    return 0;
}

sys_(getsockname, int fd, struct sockaddr *addr, socklen_t *addrlen)
{
    return socket_name_to_user(fd, addr, addrlen, false);
}

sys_(getpeername, int fd, struct sockaddr *addr, socklen_t *addrlen)
{
    return socket_name_to_user(fd, addr, addrlen, true);
}

//要IPC

// sys_(waitpid, int pid, int *status, uint64_t options)

// {
//     pcb_t wait_p;
//     if (get_current_task()->parent_group->child_pcb->size == 0) return SYSCALL_FAULT_(ECHILD);
//     if (pid == -1) goto wait;
//     wait_p = found_pcb(pid);
//     if (wait_p == NULL) return SYSCALL_FAULT_(ECHILD);
// wait:
//     int ret_pid = 0;
//     int   status0 = waitpid(pid, &ret_pid);
//     if (status) *status = status0;
//     return ret_pid;
// }

sys_(wait4, unsigned long pid_value, int *status, int options, void *rusage)
{
    static constexpr int LINUX_WNOHANG    = 1;
    static constexpr int LINUX_WUNTRACED  = 2;
    static constexpr int LINUX_WCONTINUED = 8;

    pcb_t parent = get_current_task()->parent_group;
    long  pid    = (long)(int32_t)(uint32_t)pid_value;
    bool  trace  = trace_xbps_wait_task();
    if (parent == NULL || parent->child_pcb == NULL) return SYSCALL_FAULT_(ECHILD);
    if ((options & ~(LINUX_WNOHANG | LINUX_WUNTRACED | LINUX_WCONTINUED)) != 0) return SYSCALL_FAULT_(EINVAL);
    if (wait4_find_child(parent, pid) == NULL) return SYSCALL_FAULT_(ECHILD);

    if (trace)
    {
        write_serial_fmt("[DEBUG-xbps-wait] enter parent=%s parent_pid=%llu wait_pid=%ld options=0x%x children=%llu ipc=%llu\n",
                         parent->name,
                         (unsigned long long)parent->pid,
                         pid,
                         options,
                         (unsigned long long)parent->child_pcb->size,
                         parent->ipc_queue != NULL ? (unsigned long long)parent->ipc_queue->size : 0ULL);
    }

    pcb_t zombie = wait4_find_zombie_child(parent, pid);
    if (zombie != NULL) return wait4_reap_child(parent, zombie, status, (struct rusage *)rusage);
    if (options & LINUX_WNOHANG) return 0;

    uint64_t spins = 0;
    while (true)
    {
        zombie = wait4_find_zombie_child(parent, pid);
        if (zombie != NULL) return wait4_reap_child(parent, zombie, status, (struct rusage *)rusage);

        if (wait4_find_child(parent, pid) == NULL) return SYSCALL_FAULT_(ECHILD);

        ipc_message_t message = wait4_pop_exit_message(parent, pid, false);
        if (message == NULL)
        {
            if (trace && (spins == 1000 || spins == 10000 || spins == 100000))
            {
                write_serial_fmt("[DEBUG-xbps-wait] waiting parent=%s wait_pid=%ld children=%llu ipc=%llu spins=%llu\n",
                                 parent->name,
                                 pid,
                                 (unsigned long long)parent->child_pcb->size,
                                 parent->ipc_queue != NULL ? (unsigned long long)parent->ipc_queue->size : 0ULL,
                                 (unsigned long long)spins);
            }
            spins++;
            __asm__ volatile("pause");
            scheduler_yield();
            continue;
        }

        int exit_code = (int)message->data[0] | ((int)message->data[1] << 8) | ((int)message->data[2] << 16) |
                        ((int)message->data[3] << 24);
        int child_pid = message->pid;
        if (trace)
        {
            write_serial_fmt("[DEBUG-xbps-wait] got-msg parent=%s wait_pid=%ld child_pid=%d exit=%d\n",
                             parent->name,
                             pid,
                             child_pid,
                             exit_code);
        }
        free(message);

        pcb_t child = wait4_find_child(parent, child_pid);
        if (child == NULL)
        {
            if (wait4_find_child(parent, pid) == NULL) return SYSCALL_FAULT_(ECHILD);
            continue;
        }

        child->exit_code = exit_code;
        child->status    = ZOMBIE;
        return wait4_reap_child(parent, child, status, (struct rusage *)rusage);
    }
}

sys_(waitid, int idtype, uint64_t id, siginfo_t *infop, int options, void *rusage)
{
    static constexpr int LINUX_P_ALL      = 0;
    static constexpr int LINUX_P_PID      = 1;
    static constexpr int LINUX_P_PGID     = 2;
    static constexpr int LINUX_P_PIDFD    = 3;
    static constexpr int LINUX_WNOHANG    = 1;
    static constexpr int LINUX_WSTOPPED   = 2;
    static constexpr int LINUX_WEXITED    = 4;
    static constexpr int LINUX_WCONTINUED = 8;
    static constexpr int LINUX_WNOWAIT    = 0x01000000;

    pcb_t parent = get_current_task()->parent_group;
    (void)rusage;
    if (parent == NULL || parent->child_pcb == NULL) return SYSCALL_FAULT_(ECHILD);
    if (idtype < LINUX_P_ALL || idtype > LINUX_P_PIDFD) return SYSCALL_FAULT_(EINVAL);
    if (idtype == LINUX_P_PIDFD) return SYSCALL_FAULT_(EINVAL);
    if ((options & ~(LINUX_WNOHANG | LINUX_WSTOPPED | LINUX_WEXITED | LINUX_WCONTINUED | LINUX_WNOWAIT)) != 0)
        return SYSCALL_FAULT_(EINVAL);
    if ((options & (LINUX_WEXITED | LINUX_WSTOPPED | LINUX_WCONTINUED)) == 0) return SYSCALL_FAULT_(EINVAL);
    if ((options & LINUX_WEXITED) == 0) return SYSCALL_FAULT_(ECHILD);
    if (waitid_find_child(parent, idtype, id) == NULL) return SYSCALL_FAULT_(ECHILD);

    while (true)
    {
        pcb_t zombie = waitid_find_zombie_child(parent, idtype, id);
        if (zombie != NULL)
        {
            int ret = waitid_copy_siginfo(parent, zombie, infop);
            if (ret < 0) return SYSCALL_FAULT_(-ret);

            if ((options & LINUX_WNOWAIT) == 0)
            {
                wait4_discard_exit_message(parent, (int)zombie->pid);
                kill_proc(zombie, zombie->exit_code, false);
            }
            return 0;
        }

        if (waitid_find_child(parent, idtype, id) == NULL) return SYSCALL_FAULT_(ECHILD);

        ipc_message_t message = waitid_pop_exit_message(parent, idtype, id, false);
        if (message != NULL)
        {
            int exit_code = (int)message->data[0] | ((int)message->data[1] << 8) |
                            ((int)message->data[2] << 16) | ((int)message->data[3] << 24);
            pcb_t child = waitid_find_child(parent, LINUX_P_PID, (uint64_t)message->pid);
            if (child == NULL)
            {
                free(message);
                continue;
            }

            child->exit_code = exit_code;
            child->status    = ZOMBIE;
            int ret = waitid_copy_siginfo(parent, child, infop);
            if (ret < 0)
            {
                waitid_requeue_exit_message(parent, message);
                return SYSCALL_FAULT_(-ret);
            }

            if (options & LINUX_WNOWAIT)
            {
                waitid_requeue_exit_message(parent, message);
                return 0;
            }

            free(message);
            kill_proc(child, child->exit_code, false);
            return 0;
        }

        if (options & LINUX_WNOHANG)
        {
            if (infop != NULL)
            {
                siginfo_t empty_info;
                memset(&empty_info, 0, sizeof(empty_info));
                if (!copy_to_user_pagedir(parent->pagedir, infop, &empty_info, sizeof(empty_info)))
                    return SYSCALL_FAULT_(EFAULT);
            }
            return 0;
        }

        scheduler_sleep_ns(1000000ULL);
    }
}

sys_(sigret)
{
    return signal_return(regs);
}

sys_(getpid)
{
    if (unlikely(arg0 == UINT64_MAX || arg1 == UINT64_MAX || arg2 == UINT64_MAX || arg3 == UINT64_MAX ||
                 arg4 == UINT64_MAX))
        return 1;
    return get_current_task()->parent_group->pid;
}

sys_(socket, int domain, int type, int protocol)
{
    int sock_type = type & SOCK_TYPE_MASK;
    uint64_t fd_flags = 0;
    if (type & SOCK_CLOEXEC) fd_flags |= O_CLOEXEC;
    if (type & SOCK_NONBLOCK) fd_flags |= O_NONBLOCK;

    int ret = socket_open(domain, sock_type, protocol);
    if (trace_udev_task() || domain == AF_NETLINK)
        write_serial_fmt("[udev-trace] sys:socket task=%s domain=%d type=0x%x sock_type=%d protocol=%d ret=%d\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         domain,
                         type,
                         sock_type,
                         protocol,
                         ret);
    if (ret < 0) return SYSCALL_FAULT_(-ret);
    if (fd_flags != 0)
    {
        fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, ret);
        if (handle != NULL)
        {
            handle->flags |= fd_flags;
            handle->node->flags |= fd_flags;
            if (handle->node->type & file_socket)
            {
                int flags_ret = socket_apply_flags(handle->node, handle->node->flags);
                if (flags_ret < 0) {
                    socketfs_close_fd(ret);
                    return SYSCALL_FAULT_(-flags_ret);
                }
            }
        }
    }
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, ret);
    trace_udev_fd_result("socket-ok", ret, handle, ((uint64_t)(uint32_t)domain << 32) | (uint32_t)sock_type,
                         (uint32_t)protocol, ret);
    return ret;
}

sys_(socketpair, int domain, int type, int protocol, int *sv)
{
    if (sv == NULL) return SYSCALL_FAULT_(EFAULT);
    int sock_type = type & SOCK_TYPE_MASK;
    uint64_t fd_flags = 0;
    if (type & SOCK_CLOEXEC) fd_flags |= O_CLOEXEC;
    if (type & SOCK_NONBLOCK) fd_flags |= O_NONBLOCK;

    if (domain == AF_UNIX || domain == AF_LOCAL)
    {
        int fds[2] = {-1, -1};
        int ret = unix_socketpair(sock_type, protocol, fds);
        if (trace_udev_task())
            write_serial_fmt("[udev-trace] sys:socketpair task=%s domain=%d type=0x%x protocol=%d ret=%d fd0=%d fd1=%d\n",
                             get_current_task() != NULL ? get_current_task()->name : "(null)",
                             domain,
                             type,
                             protocol,
                             ret,
                             fds[0],
                             fds[1]);
        if (ret < 0) return SYSCALL_FAULT_(-ret);

        if (fd_flags != 0)
        {
            for (size_t i = 0; i < 2; i++)
            {
                fd_file_handle *handle =
                    (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fds[i]);
                if (handle == NULL || handle->node == NULL) continue;
                handle->flags |= fd_flags;
                handle->node->flags |= fd_flags;
                if (handle->node->type & file_socket)
                {
                    int flags_ret = socket_apply_flags(handle->node, handle->node->flags);
                    if (flags_ret < 0) {
                        socketfs_close_fd(fds[0]);
                        socketfs_close_fd(fds[1]);
                        return SYSCALL_FAULT_(-flags_ret);
                    }
                }
            }
        }

        page_directory_t *pagedir = current_user_pagedir();
        if (!copy_to_user_pagedir(pagedir, sv, fds, sizeof(fds))) {
            socketfs_close_fd(fds[0]);
            socketfs_close_fd(fds[1]);
            return SYSCALL_FAULT_(EFAULT);
        }
        return 0;
    }
    return SYSCALL_FAULT_(EAFNOSUPPORT);
}

sys_(connect, int fd, const struct sockaddr *addr, socklen_t addrlen)
{
    if (addr == NULL) return SYSCALL_FAULT_(EINVAL);
    if (addrlen < SOCKET_ADDR_MIN || addrlen > SOCKET_ADDR_MAX) return SYSCALL_FAULT_(EINVAL);
    socket_addr_storage kaddr;
    memset(&kaddr, 0, sizeof(kaddr));
    if (!copy_from_user_pagedir(current_user_pagedir(), &kaddr, addr, addrlen)) return SYSCALL_FAULT_(EFAULT);
    trace_udev_sockaddr("connect", (const struct sockaddr *)&kaddr, addrlen);
    int ret = socket_connect(fd, (const struct sockaddr *)&kaddr, addrlen);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    trace_udev_fd_result("connect", fd, handle, addrlen, 0, ret);
    if (ret < 0) return SYSCALL_FAULT_(-ret);
    return ret;
}

sys_(accept, int fd, struct sockaddr *addr, socklen_t *addrlen)
{
    socklen_t kaddrlen = SOCKET_ADDR_MAX;
    if (addrlen != NULL && !copy_from_user_pagedir(current_user_pagedir(), &kaddrlen, addrlen, sizeof(kaddrlen)))
        return SYSCALL_FAULT_(EFAULT);
    if (addr != NULL && addrlen == NULL) return SYSCALL_FAULT_(EINVAL);
    if (kaddrlen > SOCKET_ADDR_MAX) kaddrlen = SOCKET_ADDR_MAX;
    socklen_t user_addr_capacity = kaddrlen;

    socket_addr_storage kaddr;
    memset(&kaddr, 0, sizeof(kaddr));
    int ret = socket_accept(fd, addr ? (struct sockaddr *)&kaddr : NULL, addr ? &kaddrlen : NULL);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    trace_udev_fd_result("accept", fd, handle, kaddrlen, 0, ret);
    if (ret >= 0) trace_udev_sockaddr("accept", addr ? (const struct sockaddr *)&kaddr : NULL, kaddrlen);
    if (ret < 0) return SYSCALL_FAULT_(-ret);
    if (addr != NULL && !copy_to_user_pagedir(current_user_pagedir(), addr, &kaddr, MIN(user_addr_capacity, kaddrlen))) {
        socketfs_close_fd(ret);
        return SYSCALL_FAULT_(EFAULT);
    }
    if (addrlen != NULL && !copy_to_user_pagedir(current_user_pagedir(), addrlen, &kaddrlen, sizeof(kaddrlen))) {
        socketfs_close_fd(ret);
        return SYSCALL_FAULT_(EFAULT);
    }
    return ret;
}

sys_(accept4, int fd, struct sockaddr *addr, socklen_t *addrlen, int flags)
{
    if ((flags & ~(SOCK_CLOEXEC | SOCK_NONBLOCK)) != 0) return SYSCALL_FAULT_(EINVAL);

    uint64_t ret = sys_accept(fd, addr, addrlen, 0, 0, 0, regs);
    if ((int64_t)ret < 0) return ret;

    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, (size_t)ret);
    if (handle != NULL)
    {
        if (flags & SOCK_CLOEXEC) handle->flags |= O_CLOEXEC;
        if (flags & SOCK_NONBLOCK)
        {
            handle->flags |= O_NONBLOCK;
            handle->node->flags |= O_NONBLOCK;
            if (handle->node->type & file_socket)
            {
                int flag_ret = socket_apply_flags(handle->node, handle->node->flags);
                if (flag_ret < 0) {
                    socketfs_close_fd((int)ret);
                    return SYSCALL_FAULT_(-flag_ret);
                }
            }
        }
    }

    return ret;
}


sys_(stat, char *fn, struct stat *buf)
{
    if (unlikely(fn == NULL || buf == NULL)) return SYSCALL_FAULT_(EINVAL);

    char *user_path = NULL;
    int ret = copy_string_from_user(&user_path, fn, USER_PATH_MAX);
    if (ret < 0) return SYSCALL_FAULT_((int)-ret);

    char *path = vfs_cwd_path_build(user_path);
    free(user_path);
    if (path == NULL) return SYSCALL_FAULT_(ENOMEM);

    struct stat kstat;
    uint64_t stat_ret = stat_kernel_path(path, &kstat);
    if (trace_udev_path(path))
    {
        write_serial_fmt("[udev-trace] sys:stat task=%s path=%s ret=%lld mode=0%llo rdev=%llu size=%llu\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         path,
                         (long long)stat_ret,
                         (unsigned long long)kstat.st_mode,
                         (unsigned long long)kstat.st_rdev,
                         (unsigned long long)kstat.st_size);
    }
    free(path);
    if ((int64_t)stat_ret < 0) return stat_ret;
    return copy_stat_to_user(buf, &kstat);
}


sys_(arch_prctl, uint64_t code, uint64_t addr)
{
    tcb_t thread = get_current_task();
    switch (code)
    {
    case ARCH_SET_FS:
        thread->fs_base = addr;
        if (thread->parent_group != NULL && thread->parent_group->linux_abi && addr != 0) thread->fs = 0;
        write_fsbase(thread->fs_base);
        break;
    case ARCH_GET_FS: return thread->fs_base;
    // case ARCH_SET_GS:
    //     thread->gs_base = addr;
    //     write_gsbase(thread->gs_base);
    //     break;
    // case ARCH_GET_GS: return thread->gs_base;
    default: return SYSCALL_FAULT;
    }
    return 0;
}

#define PR_SET_NAME 15
#define PR_GET_NAME 16

sys_(prctl, int option, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    (void)a3; (void)a4; (void)a5;
    tcb_t task = get_current_task();
    switch (option) {
    case PR_SET_NAME:
        if (task == NULL) return SYSCALL_FAULT_(ESRCH);
        if (a2 == 0) return SYSCALL_FAULT_(EFAULT);
        {
            page_directory_t *pagedir = current_user_pagedir();
            char name[32];
            if (!copy_from_user_pagedir(pagedir, name, (void *)a2, sizeof(name) - 1))
                return SYSCALL_FAULT_(EFAULT);
            name[sizeof(name) - 1] = '\0';
            strncpy(task->name, name, sizeof(task->name) - 1);
            if (task->parent_group != NULL)
                strncpy(task->parent_group->name, name, sizeof(task->parent_group->name) - 1);
        }
        return 0;
    case PR_GET_NAME:
        if (task == NULL) return SYSCALL_FAULT_(ESRCH);
        if (a2 == 0) return SYSCALL_FAULT_(EFAULT);
        {
            page_directory_t *pagedir = current_user_pagedir();
            if (!copy_to_user_pagedir(pagedir, (void *)a2, task->name, sizeof(task->name)))
                return SYSCALL_FAULT_(EFAULT);
        }
        return 0;
    default:
        return 0;
    }
}

sys_(yield)
{
    scheduler_yield();
    return 0;
}

sys_(uname, struct utsname *utsname)
{
    if (unlikely(utsname == NULL)) return SYSCALL_FAULT_(EINVAL);
    struct utsname kname;
    memset(&kname, 0, sizeof(kname));
    char sysname[] = "XJ380";
    char machine[] = "x86_64";
    char release[] = "XSK 2.1"; // byd 咱就非要检查吗
    char version[] = KN_VERSION;
    memcpy(kname.sysname, sysname, sizeof(sysname));
    memcpy(kname.nodename, "localhost", 10);
    memcpy(kname.release, release, sizeof(release));
    memcpy(kname.version, version, sizeof(version));
    memcpy(kname.machine, machine, sizeof(machine));
    if (!copy_to_user_pagedir(current_user_pagedir(), utsname, &kname, sizeof(kname))) return SYSCALL_FAULT_(EFAULT);
    return 0;
}
void scheduler_nano_sleep(uint64_t nano) {
    scheduler_sleep_ns(nano);
}

static uint64_t clock_now_ns_for_sleep(int clockid)
{
    switch (clockid)
    {
    case 0:
        return realtime_ns();
    case 1:
    case 4:
    case 6:
    case 7:
        return bootNanoTime();
    default:
        return UINT64_MAX;
    }
}

static uint64_t timespec_to_ns_checked(const struct timespec *ts, bool *ok)
{
    if (ok != NULL) *ok = false;
    if (ts == NULL) return 0;
    if (ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000L) return 0;
    if ((uint64_t)ts->tv_sec > (UINT64_MAX - (uint64_t)ts->tv_nsec) / 1000000000ULL) return 0;
    if (ok != NULL) *ok = true;
    return (uint64_t)ts->tv_sec * 1000000000ULL + (uint64_t)ts->tv_nsec;
}

static bool timeval_to_ns_checked(const struct timeval *value, uint64_t *out)
{
    if (value == NULL || out == NULL) return false;
    if (value->tv_sec < 0 || value->tv_usec < 0 || value->tv_usec >= 1000000L) return false;
    if ((uint64_t)value->tv_sec > (UINT64_MAX - (uint64_t)value->tv_usec * 1000ULL) / 1000000000ULL)
        return false;

    *out = (uint64_t)value->tv_sec * 1000000000ULL + (uint64_t)value->tv_usec * 1000ULL;
    return true;
}

static struct timeval ns_to_timeval(uint64_t value)
{
    struct timeval result = {};
    result.tv_sec = (long)(value / 1000000000ULL);
    result.tv_usec = (long)((value % 1000000000ULL) / 1000ULL);
    return result;
}

static uint64_t itimer_remaining_ns(pcb_t process, uint64_t now)
{
    return process->itimer_real_at_ns > now ? process->itimer_real_at_ns - now : 0;
}

void syscall_itimer_tick()
{
    if (pcb_group_queue == NULL) return;

    const uint64_t now = bootNanoTime();
    spin_lock(&pcb_group_queue->lock);
    queue_foreach(pcb_group_queue, node)
    {
        pcb_t process = (pcb_t)node->data;
        if (process == NULL || process->status == DEATH || process->status == OUT || process->status == ZOMBIE)
            continue;

        bool expired = false;
        spin_lock(&process->itimer_lock);
        if (process->itimer_real_at_ns != 0 && now >= process->itimer_real_at_ns)
        {
            process->itimer_real_at_ns = process->itimer_real_interval_ns == 0
                                             ? 0
                                             : now + process->itimer_real_interval_ns;
            expired = true;
        }
        spin_unlock(&process->itimer_lock);

        // ITIMER_REAL is process-scoped; signal delivery handles all threads in the group.
        if (expired) signal_send_process(process, SIGALRM);
    }
    spin_unlock(&pcb_group_queue->lock);
}

sys_(alarm, uint64_t seconds)
{
    tcb_t task = get_current_task();
    pcb_t process = task != NULL ? task->parent_group : NULL;
    if (process == NULL) return SYSCALL_FAULT_(ESRCH);
    if (seconds > UINT64_MAX / 1000000000ULL) return SYSCALL_FAULT_(EINVAL);

    const uint64_t now = bootNanoTime();
    spin_lock(&process->itimer_lock);
    const uint64_t remaining = itimer_remaining_ns(process, now);
    process->itimer_real_at_ns = seconds == 0 ? 0 : now + seconds * 1000000000ULL;
    process->itimer_real_interval_ns = 0;
    spin_unlock(&process->itimer_lock);

    return (remaining + 999999999ULL) / 1000000000ULL;
}

sys_(setitimer, int which, const struct itimerval *value, struct itimerval *old_value)
{
    constexpr int ITIMER_REAL = 0;
    if (which != ITIMER_REAL) return SYSCALL_FAULT_(EINVAL);

    tcb_t task = get_current_task();
    pcb_t process = task != NULL ? task->parent_group : NULL;
    if (process == NULL) return SYSCALL_FAULT_(ESRCH);

    struct itimerval requested = {};
    uint64_t value_ns = 0;
    uint64_t interval_ns = 0;
    if (value != NULL)
    {
        if (!copy_from_user_pagedir(current_user_pagedir(), &requested, value, sizeof(requested)))
            return SYSCALL_FAULT_(EFAULT);
        if (!timeval_to_ns_checked(&requested.it_value, &value_ns) ||
            !timeval_to_ns_checked(&requested.it_interval, &interval_ns))
            return SYSCALL_FAULT_(EINVAL);
    }

    const uint64_t now = bootNanoTime();
    struct itimerval previous = {};
    spin_lock(&process->itimer_lock);
    previous.it_value = ns_to_timeval(itimer_remaining_ns(process, now));
    previous.it_interval = ns_to_timeval(process->itimer_real_interval_ns);
    if (value != NULL)
    {
        process->itimer_real_at_ns = value_ns == 0 ? 0 : now + value_ns;
        process->itimer_real_interval_ns = interval_ns;
    }
    spin_unlock(&process->itimer_lock);

    if (old_value != NULL && !copy_to_user_pagedir(current_user_pagedir(), old_value, &previous, sizeof(previous)))
        return SYSCALL_FAULT_(EFAULT);
    return 0;
}

sys_(nano_sleep, void *time_handle)
{
    struct timespec k_req;
    if (unlikely(time_handle == NULL)) return SYSCALL_FAULT_(EINVAL);
    if (!copy_from_user_pagedir(get_current_task()->parent_group->pagedir, &k_req, time_handle, sizeof(k_req)))
    {
        return SYSCALL_FAULT_(EFAULT);
    }
    bool ok = false;
    uint64_t nsec = timespec_to_ns_checked(&k_req, &ok);
    if (!ok) return SYSCALL_FAULT_(EINVAL);
    scheduler_nano_sleep(nsec);
    return 0;
}

sys_(clock_nanosleep, int clockid, int flags, const struct timespec *request, struct timespec *remain)
{
    (void)remain;
    constexpr int TIMER_ABSTIME = 1;
    if (request == NULL) return SYSCALL_FAULT_(EFAULT);
    if ((flags & ~TIMER_ABSTIME) != 0) return SYSCALL_FAULT_(EINVAL);

    uint64_t now = clock_now_ns_for_sleep(clockid);
    if (now == UINT64_MAX) return SYSCALL_FAULT_(EINVAL);

    struct timespec k_req;
    if (!copy_from_user_pagedir(current_user_pagedir(), &k_req, request, sizeof(k_req)))
        return SYSCALL_FAULT_(EFAULT);

    bool ok = false;
    uint64_t target_or_delta = timespec_to_ns_checked(&k_req, &ok);
    if (!ok) return SYSCALL_FAULT_(EINVAL);

    uint64_t sleep_ns = target_or_delta;
    if (flags & TIMER_ABSTIME) sleep_ns = target_or_delta > now ? target_or_delta - now : 0;
    scheduler_nano_sleep(sleep_ns);
    return 0;
}


sys_(ioctl, int fd, uint64_t options, void *arg2)
{
    pcb_t process = get_current_task()->parent_group;
    if (unlikely(fd < 0)) return SYSCALL_FAULT_(EINVAL);
    fd_file_handle *handle =  (fd_file_handle*)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL) return SYSCALL_FAULT_(EBADF);
    uint32_t request = (uint32_t)options;
    if (trace_udev_task())
    {
        write_serial_fmt("[udev-trace] sys:ioctl task=%s fd=%d req=0x%x raw=0x%llx arg=0x%llx node=%p type=0x%x fsid=%u handle=%p rdev=%llu\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         fd,
                         request,
                         (unsigned long long)options,
                         (unsigned long long)(uintptr_t)arg2,
                         handle->node,
                         handle->node != NULL ? handle->node->type : 0,
                         handle->node != NULL ? handle->node->fsid : 0,
                         handle->node != NULL ? handle->node->handle : NULL,
                         handle->node != NULL ? (unsigned long long)handle->node->rdev : 0);
    }

    bool immediate_int_arg = request == KDSETMODE || request == KDSKBMODE || request == VT_ACTIVATE ||
                             request == TIOCGPTPEER ||
                             request == VT_WAITACTIVE ||
                             (_IOC_TYPE(request) == 'E' && (_IOC_NR(request) == 0x90 || _IOC_NR(request) == 0x91));
    size_t arg_size = immediate_int_arg ? 0 : ioctl_arg_size(request);
    void *karg = immediate_int_arg ? (void *)(uintptr_t)arg2 : arg2;
    if (arg_size > 0)
    {
        if (arg2 == NULL) return SYSCALL_FAULT_(EFAULT);
        karg = calloc(1, arg_size);
        if (karg == NULL) return SYSCALL_FAULT_(ENOMEM);
        if (ioctl_reads_user(request) && !copy_from_user_pagedir(current_user_pagedir(), karg, arg2, arg_size))
        {
            free(karg);
            return SYSCALL_FAULT_(EFAULT);
        }
    }
    else if (arg2 == NULL)
    {
        karg = NULL;
    }

    if (request == FIONBIO)
    {
        int nonblock = 0;
        if (karg == NULL)
        {
            return SYSCALL_FAULT_(EFAULT);
        }
        nonblock = *(int *)karg;
        if (nonblock) {
            handle->flags |= O_NONBLOCK;
            handle->node->flags |= O_NONBLOCK;
        } else {
            handle->flags &= ~O_NONBLOCK;
            handle->node->flags &= ~O_NONBLOCK;
        }
        int ret = 0;
        if (handle->node->type & file_socket) ret = socket_apply_flags(handle->node, handle->node->flags);
        if (arg_size > 0) free(karg);
        if (trace_udev_task()) write_serial_fmt("[udev-trace] sys:ioctl-fionbio ret=%d\n", ret);
        return ret < 0 ? SYSCALL_FAULT_(-ret) : 0;
    }

    int ret = vfs_ioctl(handle->node, request, karg);
    if (ret >= 0 && arg_size > 0 && ioctl_writes_user(request) &&
        !copy_to_user_pagedir(current_user_pagedir(), arg2, karg, arg_size))
    {
        free(karg);
        return SYSCALL_FAULT_(EFAULT);
    }
    if (arg_size > 0) free(karg);
    if (trace_ptyxis_task() && handle->node != NULL && (handle->node->type & (file_ptmx | file_pts)))
        write_serial_fmt("[DEBUG-ptyxis] ioctl fd=%d req=0x%x ret=%d node=%p type=0x%x handle=%p ref=%u\n",
                         fd, request, ret, handle->node, handle->node->type, handle->node->handle,
                         handle->node->refcount);
    if (trace_udev_task()) write_serial_fmt("[udev-trace] sys:ioctl ret=%d fd=%d req=0x%x\n", ret, fd, request);
    return ret;
}

sys_(writev, int fd, struct iovec *iov, int iovcnt)
{
    if (unlikely(fd < 0 || iov == NULL)) return SYSCALL_FAULT_(EINVAL);
    if (unlikely(iovcnt < 0 || (size_t)iovcnt > USER_IOV_MAX)) return SYSCALL_FAULT_(EINVAL);
    if (iovcnt == 0) return 0;
    size_t iov_bytes = 0;
    if (!checked_mul_size((size_t)iovcnt, sizeof(struct iovec), &iov_bytes) ||
        !user_range_mapped(current_user_pagedir(), iov, iov_bytes))
    {
        return SYSCALL_FAULT_(EFAULT);
    }
    page_directory_t *pagedir = get_current_task()->parent_group->pagedir;
    fd_file_handle *handle =  (fd_file_handle*)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL) return SYSCALL_FAULT_(EBADF);
    if (handle->node->type & file_socket)
    {
        size_t total = 0;
        for (int i = 0; i < iovcnt; i++)
        {
            struct iovec kiov;
            if (!copy_from_user_pagedir(pagedir, &kiov, &iov[i], sizeof(kiov)))
            {
                return total > 0 ? total : SYSCALL_FAULT_(EFAULT);
            }
            int64_t ret = write_from_user_buffer(handle, (const uint8_t *)kiov.iov_base, kiov.iov_len, true);
            if (ret < 0)
            {
                if (total > 0) return total;
                return SYSCALL_FAULT_((int)-ret);
            }
            if (!checked_add_size(total, (size_t)ret, &total)) return SYSCALL_FAULT_(EINVAL);
            if ((size_t)ret < kiov.iov_len) break;
        }
        return total;
    }
    size_t          total  = 0;
    for (int i = 0; i < iovcnt; i++)
    {
        struct iovec kiov;
        if (!copy_from_user_pagedir(pagedir, &kiov, &iov[i], sizeof(kiov)))
        {
            return total > 0 ? total : SYSCALL_FAULT_(EFAULT);
        }
        int64_t status = write_from_user_buffer(handle, (const uint8_t *)kiov.iov_base, kiov.iov_len, false);
        if (status < 0) return total > 0 ? total : SYSCALL_FAULT_((int)-status);
        if (!checked_add_size(total, (size_t)status, &total)) return SYSCALL_FAULT_(EINVAL);
        if ((size_t)status < kiov.iov_len) break;
    }
    return total;
}

sys_(readv, int fd, struct iovec *iov, int iovcnt0)
{
    if (unlikely(fd < 0 || iov == NULL)) return SYSCALL_FAULT_(EINVAL);
    if (unlikely(iovcnt0 < 0 || (size_t)iovcnt0 > USER_IOV_MAX)) return SYSCALL_FAULT_(EINVAL);
    if (iovcnt0 == 0) return 0;
    size_t          iovcnt = (size_t)iovcnt0;
    fd_file_handle *handle =  (fd_file_handle*)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL) return SYSCALL_FAULT_(EBADF);

    size_t iov_bytes = 0;
    if (!checked_mul_size(iovcnt, sizeof(struct iovec), &iov_bytes)) return SYSCALL_FAULT_(EFAULT);
    struct iovec *kiov = (struct iovec *)malloc(iov_bytes);
    if (kiov == NULL) return SYSCALL_FAULT_(ENOMEM);
    if (!copy_from_user_pagedir(current_user_pagedir(), kiov, iov, iov_bytes))
    {
        free(kiov);
        return SYSCALL_FAULT_(EFAULT);
    }

    size_t total = 0;
    for (size_t i = 0; i < iovcnt; i++)
    {
        if (kiov[i].iov_len == 0) continue;
        uint64_t ret = sys_read(fd, (uint8_t *)kiov[i].iov_base, kiov[i].iov_len, 0, 0, 0, regs);
        if ((int64_t)ret < 0)
        {
            free(kiov);
            return total > 0 ? total : ret;
        }
        if (!checked_add_size(total, (size_t)ret, &total))
        {
            free(kiov);
            return SYSCALL_FAULT_(EINVAL);
        }
        if ((size_t)ret < kiov[i].iov_len) break;
    }

    free(kiov);
    return total;
}
static mutex_t mm_op_lock = {SPIN_INIT, MUTEX_UNLOCKED, NULL, NULL, 0, false};

static void mm_op_lock_acquire()
{
    mutex_lock(&mm_op_lock);
}

static void mm_op_lock_release()
{
    mutex_unlock(&mm_op_lock);
}

static bool mapped_page_intersects(page_directory_t *pagedir, uint64_t start, uint64_t length)
{
    if (pagedir == NULL || length == 0) return true;

    for (uint64_t offset = 0; offset < length; offset += PAGE_SIZE)
    {
        if (translate_address(pagedir, start + offset) != 0) return true;
    }
    return false;
}

static bool map_zero_user_range(page_directory_t *pagedir, uint64_t start, uint64_t length, uint64_t flags)
{
    if (pagedir == NULL) return false;

    for (uint64_t page = start; page < start + length; page += PAGE_SIZE) {
        uint64_t frame = alloc_frames(1);
        if (frame == 0) {
            unmap_page_range(pagedir, start, page - start);
            return false;
        }
        memset(phys_to_virt(frame), 0, PAGE_SIZE);
        page_map_to(pagedir, page, frame, flags | PTE_FRAME_ALLOCATED);
    }
    return true;
}

static bool user_range_available(pcb_t process, uint64_t start, uint64_t length)
{
    if (process == NULL || process->pagedir == NULL) return false;
    if (check_user_overflow(start, length)) return false;
    if (vma_find_intersection(&process->vma_manager, start, start + length)) return false;
    if (mapped_page_intersects(process->pagedir, start, length)) return false;
    return true;
}

static uint64_t find_free_pagetable_range(page_directory_t *pagedir, uint64_t start, uint64_t end, uint64_t length)
{
    if (pagedir == NULL || start >= end || length == 0 || length > end - start) return 0;

    uint64_t candidate = start;
    uint64_t limit = end - length;
    while (candidate <= limit)
    {
        bool occupied = false;
        for (uint64_t offset = 0; offset < length; offset += PAGE_SIZE)
        {
            if (translate_address(pagedir, candidate + offset) != 0)
            {
                candidate = ((candidate + offset) & PAGE_MASK) + PAGE_SIZE;
                occupied = true;
                break;
            }
        }
        if (!occupied) return candidate;
    }
    return 0;
}

static const char *trace_task_name()
{
    tcb_t task = get_current_task();
    if (task == NULL) return "?";
    if (task->name[0] != '\0') return task->name;
    if (task->parent_group != NULL && task->parent_group->name[0] != '\0') return task->parent_group->name;
    return "?";
}

static bool trace_name_contains(const char *name, const char *needle)
{
    return name != NULL && needle != NULL && strstr(name, needle) != NULL;
}

static bool task_shm_trace_enabled()
{
    tcb_t task = get_current_task();
    if (task == NULL) return false;
    const char *task_name = task->name;
    const char *proc_name = task->parent_group != NULL ? task->parent_group->name : NULL;
    // return trace_name_contains(task_name, "labwc") || trace_name_contains(proc_name, "labwc") ||
    //        trace_name_contains(task_name, "weston") || trace_name_contains(proc_name, "weston") ||
    //        trace_name_contains(task_name, "seatd") || trace_name_contains(proc_name, "seatd") ||
    //        trace_name_contains(task_name, "pango") || trace_name_contains(proc_name, "pango") ||
    //        trace_name_contains(task_name, "fontcon") || trace_name_contains(proc_name, "fontcon");
    return 0;
}

static bool task_java_trace_enabled()
{
    tcb_t task = get_current_task();
    if (task == NULL || task->parent_group == NULL) return false;
    return trace_name_contains(task->name, "java") || trace_name_contains(task->parent_group->name, "java");
}

static bool path_shm_trace_enabled(const char *path)
{
    return 0;
}

static bool fd_shm_trace_enabled(fd_file_handle *handle)
{
    if (handle == NULL || handle->node == NULL) return false;

    char *path = vfs_get_fullpath(handle->node);
    bool trace = path_shm_trace_enabled(path);
    free(path);
    if (trace) return true;

    return task_shm_trace_enabled() && (handle->node->type & file_anon);
}

static uint64_t find_user_mmap_range(pcb_t process, uint64_t hint, uint64_t length)
{
    if (process == NULL || length == 0) return 0;

    uint64_t start_addr = hint >= USER_MMAP_START ? (hint & PAGE_MASK) : USER_MMAP_START;
    if (start_addr >= USER_BRK_START || length > USER_BRK_START - start_addr) return 0;

    uint64_t candidate = start_addr;
    for (vma_t *vma = process->vma_manager.vma_list; vma != NULL; vma = vma->vm_next)
    {
        if (vma->vm_end <= candidate) continue;
        if (vma->vm_start > candidate)
        {
            uint64_t gap_end = MIN((uint64_t)vma->vm_start, USER_BRK_START);
            uint64_t found = find_free_pagetable_range(process->pagedir, candidate, gap_end, length);
            if (found != 0) return found;
        }
        if (vma->vm_end > candidate) candidate = (vma->vm_end + PAGE_SIZE - 1) & PAGE_MASK;
        if (candidate >= USER_BRK_START || length > USER_BRK_START - candidate) return 0;
    }

    return find_free_pagetable_range(process->pagedir, candidate, USER_BRK_START, length);
}

static uint64_t prot_to_pte_flags(uint64_t prot)
{
    uint64_t flags = PTE_USER;
    if (prot != PROT_NONE) {
        flags |= PTE_PRESENT;
        if (prot & PROT_WRITE) flags |= PTE_WRITEABLE;
        if (!(prot & PROT_EXEC)) flags |= PTE_NO_EXECUTE;
    }
    return flags;
}

static bool lazy_sys_range_end(uint64_t start, uint64_t count, uint64_t *end)
{
    if (end == NULL || count > __UINT64_MAX__ / PAGE_SIZE) return false;
    uint64_t length = count * PAGE_SIZE;
    if (start > __UINT64_MAX__ - length) return false;
    *end = start + length;
    return true;
}

static void *lazy_sys_remove_index_locked(lock_queue *queue, size_t index)
{
    if (queue == NULL) return NULL;
    queue_foreach(queue, node)
    {
        if (node->index == index) return queue_remove_node_locked(queue, node);
    }
    return NULL;
}

static void update_lazy_pte_flags(pcb_t process, uint64_t start, uint64_t end, uint64_t pte_flags)
{
    if (process == NULL || process->virt_queue == NULL) return;

    if (start >= end) return;
    for (;;) {
        spin_lock(&process->virt_queue->lock);
        lock_node *match = NULL;
        queue_foreach(process->virt_queue, node)
        {
            mm_virtual_page_t *candidate = (mm_virtual_page_t *)node->data;
            if (candidate == NULL) continue;
            uint64_t vpage_end = 0;
            if (!lazy_sys_range_end(candidate->start, candidate->count, &vpage_end)) continue;
            if (vpage_end > start && candidate->start < end && candidate->pte_flags != pte_flags) {
                match = node;
                break;
            }
        }
        if (match == NULL) {
            spin_unlock(&process->virt_queue->lock);
            break;
        }

        mm_virtual_page_t *old = (mm_virtual_page_t *)match->data;
        uint64_t vpage_start = old->start;
        uint64_t vpage_end = 0;
        if (!lazy_sys_range_end(vpage_start, old->count, &vpage_end)) {
            spin_unlock(&process->virt_queue->lock);
            break;
        }
        uint64_t overlap_start = max(vpage_start, start);
        uint64_t overlap_end = min(vpage_end, end);
        if (overlap_start == vpage_start && overlap_end == vpage_end) {
            old->pte_flags = pte_flags;
            spin_unlock(&process->virt_queue->lock);
            continue;
        }

        mm_virtual_page_t *left = NULL;
        mm_virtual_page_t *middle = NULL;
        mm_virtual_page_t *right = NULL;
        if (vpage_start < overlap_start) {
            left = (mm_virtual_page_t *)malloc(sizeof(mm_virtual_page_t));
            if (left == NULL) {
                spin_unlock(&process->virt_queue->lock);
                break;
            }
            *left = *old;
            left->start = vpage_start;
            left->count = (overlap_start - vpage_start) / PAGE_SIZE;
        }
        middle = (mm_virtual_page_t *)malloc(sizeof(mm_virtual_page_t));
        if (middle == NULL) {
            free(left);
            spin_unlock(&process->virt_queue->lock);
            break;
        }
        *middle = *old;
        middle->start = overlap_start;
        middle->count = (overlap_end - overlap_start) / PAGE_SIZE;
        middle->pte_flags = pte_flags;
        if (overlap_end < vpage_end) {
            right = (mm_virtual_page_t *)malloc(sizeof(mm_virtual_page_t));
            if (right == NULL) {
                free(left);
                free(middle);
                spin_unlock(&process->virt_queue->lock);
                break;
            }
            *right = *old;
            right->start = overlap_end;
            right->count = (vpage_end - overlap_end) / PAGE_SIZE;
        }

        size_t left_index = (size_t)-1;
        if (left != NULL) {
            left_index = queue_enqueue_locked(process->virt_queue, left);
            if (left_index == (size_t)-1) {
                free(left);
                free(middle);
                free(right);
                spin_unlock(&process->virt_queue->lock);
                break;
            }
            left->index = left_index;
        }
        middle->index = queue_enqueue_locked(process->virt_queue, middle);
        if (middle->index == (size_t)-1) {
            if (left != NULL) free(lazy_sys_remove_index_locked(process->virt_queue, left_index));
            free(middle);
            free(right);
            spin_unlock(&process->virt_queue->lock);
            break;
        }
        if (right != NULL) {
            right->index = queue_enqueue_locked(process->virt_queue, right);
            if (right->index == (size_t)-1) {
                free(lazy_sys_remove_index_locked(process->virt_queue, middle->index));
                if (left != NULL) free(lazy_sys_remove_index_locked(process->virt_queue, left_index));
                free(right);
                spin_unlock(&process->virt_queue->lock);
                break;
            }
        }
        queue_remove_node_locked(process->virt_queue, match);
        free(old);
        spin_unlock(&process->virt_queue->lock);
    }
}

static bool heap_growth_range_available(pcb_t process, uint64_t start, uint64_t end)
{
    if (process == NULL || start >= end) return true;

    vma_t *vma = process->vma_manager.vma_list;
    while (vma != NULL)
    {
        if (!(end <= vma->vm_start || start >= vma->vm_end)) return false;
        vma = vma->vm_next;
    }
    return !mapped_page_intersects(process->pagedir, start, end - start);
}

static vma_t *heap_vma_at_end(pcb_t process, uint64_t end)
{
    if (process == NULL) return NULL;

    vma_t *vma = process->vma_manager.vma_list;
    while (vma != NULL)
    {
        if (vma->vm_end == end && vma->vm_type == VMA_TYPE_ANON &&
            vma->vm_name != NULL && strcmp(vma->vm_name, "[heap]") == 0 &&
            (vma->vm_flags & (VMA_READ | VMA_WRITE | VMA_ANON)) == (VMA_READ | VMA_WRITE | VMA_ANON))
        {
            return vma;
        }
        vma = vma->vm_next;
    }

    return NULL;
}

static bool heap_insert_range(pcb_t process, uint64_t start, uint64_t end)
{
    if (process == NULL || start >= end) return true;

    vma_t *tail = heap_vma_at_end(process, start);
    if (tail != NULL)
    {
        tail->vm_end = end;
        process->vma_manager.vm_used += end - start;
        return true;
    }

    vma_t *heap_vma = vma_alloc();
    if (heap_vma == NULL) return false;

    heap_vma->vm_start = start;
    heap_vma->vm_end = end;
    heap_vma->vm_flags = VMA_READ | VMA_WRITE | VMA_ANON;
    heap_vma->vm_type = VMA_TYPE_ANON;
    heap_vma->vm_name = strdup("[heap]");
    if (heap_vma->vm_name == NULL || vma_insert(&process->vma_manager, heap_vma) != 0) {
        vma_free(heap_vma);
        return false;
    }
    return true;
}

static bool trace_brk_target(pcb_t process)
{
    return process != NULL && strcmp(process->name, "fc-match") == 0;
}

static bool map_heap_range_eager(page_directory_t *pagedir, uint64_t start, uint64_t end)
{
    if (pagedir == NULL || start >= end) return true;

    for (uint64_t address = start; address < end; address += PAGE_SIZE)
    {
        if (translate_address(pagedir, address) != 0) continue;

        uint64_t frame = alloc_frames(1);
        if (frame == 0) {
            unmap_page_range(pagedir, start, address - start);
            return false;
        }
        memset(phys_to_virt(frame), 0, PAGE_SIZE);
        page_map_to(pagedir, address, frame, PTE_USER | PTE_PRESENT | PTE_WRITEABLE | PTE_NO_EXECUTE |
                                                    PTE_FRAME_ALLOCATED);
        if (translate_address(pagedir, address) == 0)
        {
            free_frame(frame);
            unmap_page_range(pagedir, start, address - start);
            return false;
        }
    }
    return true;
}

uint64_t sys_brk(uint64_t brk) {
    pcb_t process = get_current_task()->parent_group;

    uint64_t old_brk = process != NULL ? process->brk_current : 0;

    // Linux 语义里 brk(0) 用来查询当前 program break，不能返回堆起点。
    if (!brk) {
        return process->brk_current;
    }

    // 用户堆只能在装载器预留的 brk 区间里伸缩，越界时保持原 break 不变。
    if (brk < process->brk_start || brk > process->brk_end) {
        return process->brk_current;
    }

    if (brk == process->brk_current) {
        return process->brk_current;
    }

    uint64_t old_map_end = process->brk_start;
    uint64_t new_map_end = process->brk_start;
    if (process->brk_current > process->brk_start &&
        !align_up_u64(process->brk_current, PAGE_SIZE, &old_map_end))
        return process->brk_current;
    if (brk > process->brk_start && !align_up_u64(brk, PAGE_SIZE, &new_map_end)) return process->brk_current;

    mm_op_lock_acquire();

    if (new_map_end > old_map_end) {
        if (!heap_growth_range_available(process, old_map_end, new_map_end)) {
            mm_op_lock_release();
            return process->brk_current;
        }

        if (!heap_insert_range(process, old_map_end, new_map_end)) {
            mm_op_lock_release();
            return process->brk_current;
        }

        if (!map_heap_range_eager(process->pagedir, old_map_end, new_map_end))
        {
            vma_unmap_range(&process->vma_manager, old_map_end, new_map_end);
            mm_op_lock_release();
            return process->brk_current;
        }
    }
    else if (new_map_end < old_map_end) {
        vma_unmap_range(&process->vma_manager, new_map_end, old_map_end);
        unmap_virtual_page(process, new_map_end, old_map_end - new_map_end);
        unmap_page_range(get_current_directory(), new_map_end, old_map_end - new_map_end);
    }

    process->brk_current = brk;

    if (trace_brk_target(process))
    {
        uint64_t probe = brk > process->brk_start ? (brk - 1) & PAGE_MASK : process->brk_start;
        write_serial_fmt("[DEBUG-brk] pid=%llu req=0x%llx old=0x%llx new=0x%llx map_old=0x%llx "
                         "map_new=0x%llx probe=0x%llx phys=0x%llx\n",
                         (unsigned long long)process->pid,
                         (unsigned long long)brk,
                         (unsigned long long)old_brk,
                         (unsigned long long)process->brk_current,
                         (unsigned long long)old_map_end,
                         (unsigned long long)new_map_end,
                         (unsigned long long)probe,
                         (unsigned long long)translate_address(process->pagedir, probe));
    }

    mm_op_lock_release();

    return process->brk_current;
}

sys_(mmap, uint64_t addr, size_t length, uint64_t prot, uint64_t flags, int fd,
         uint64_t offset) {

    uint64_t trace_start_ns = bootNanoTime();
    uint64_t requested_addr = addr;
    addr = addr & (~(PAGE_SIZE - 1));

    uint64_t aligned_len = 0;
    if (!align_up_u64(length, PAGE_SIZE, &aligned_len)) { return SYSCALL_FAULT_(EINVAL); }

    if (check_user_overflow(addr, aligned_len)) { return -EFAULT; }

    if (aligned_len == 0) { return SYSCALL_FAULT_(EINVAL); }
    pcb_t process = get_current_task()->parent_group;

    page_directory_t *pagedir = process->pagedir;
    vma_manager_t *mgr        = &process->vma_manager;
    fd_file_handle *file_handle = NULL;
    if (!(flags & MAP_ANONYMOUS)) {
        file_handle = (fd_file_handle *)queue_get(process->file_open, fd);
        if (file_handle == NULL || file_handle->node == NULL) return SYSCALL_FAULT_(EBADF);
        if (file_handle->node->type == file_dir) return SYSCALL_FAULT_(EACCES);
    }

    /* Address selection and VMA insertion must be one transaction. Otherwise
     * two threads can select the same gap and one spuriously fails with ENOMEM. */
    mm_op_lock_acquire();

    uint64_t       start_addr = 0;
    uint64_t       end_addr   = 0;
    if (flags & MAP_FIXED) {
        if (!addr) {
            mm_op_lock_release();
            return SYSCALL_FAULT_(EINVAL);
        }

        start_addr = addr;
        if (check_user_overflow(start_addr, aligned_len)) {
            mm_op_lock_release();
            return SYSCALL_FAULT_(EINVAL);
        }
        end_addr = start_addr + aligned_len;
    } else {
        if (process->mmap_start < USER_MMAP_START || process->mmap_start >= USER_BRK_START)
            process->mmap_start = USER_MMAP_START;
        uint64_t search_start = addr ? addr : process->mmap_start;
        if (addr) {
            start_addr = addr;
            if (start_addr < USER_MMAP_START || start_addr >= USER_BRK_START ||
                aligned_len > USER_BRK_START - start_addr) {
                mm_op_lock_release();
                return SYSCALL_FAULT_(ENOMEM);
            }
            end_addr = start_addr + aligned_len;
            if (!user_range_available(process, start_addr, aligned_len)) {
                mm_op_lock_release();
                return SYSCALL_FAULT_(ENOMEM);
            }
        } else {
            start_addr = find_user_mmap_range(process, search_start, aligned_len);
            if (start_addr == 0 && search_start != USER_MMAP_START)
                start_addr = find_user_mmap_range(process, USER_MMAP_START, aligned_len);
            if (start_addr == 0) {
                mm_op_lock_release();
                return SYSCALL_FAULT_(ENOMEM);
            }
            end_addr = start_addr + aligned_len;
        }
    }

    vma_t *vma = vma_alloc();
    if (!vma) {
        mm_op_lock_release();
        return SYSCALL_FAULT_(ENOMEM);
    }

    vma->vm_start = start_addr;
    vma->vm_end   = end_addr;
    vma->vm_flags = 0;

    if (prot & PROT_READ) vma->vm_flags |= VMA_READ;
    if (prot & PROT_WRITE) vma->vm_flags |= VMA_WRITE;
    if (prot & PROT_EXEC) vma->vm_flags |= VMA_EXEC;
    if (flags & MAP_SHARED) vma->vm_flags |= VMA_SHARED;

    if (flags & MAP_ANONYMOUS) {
        vma->vm_type   = VMA_TYPE_ANON;
        vma->vm_flags |= VMA_ANON;
        vma->vm_fd     = -1;
    } else {
        vma->vm_type   = VMA_TYPE_FILE;
        vma->vm_fd     = fd;
        vma->vm_offset = (int64_t)offset;
    }

    if (flags & MAP_FIXED) {
        vma_unmap_range(mgr, start_addr, end_addr);
        unmap_virtual_page(process, start_addr, aligned_len);
        unmap_page_range(pagedir, start_addr, aligned_len);
    }

    if (vma_insert(mgr, vma) != 0) {
        vma_free(vma);
        mm_op_lock_release();
        return SYSCALL_FAULT_(ENOMEM);
    }

    if (!(flags & MAP_FIXED) && process->mmap_start < end_addr) process->mmap_start = end_addr;

    if (!(flags & MAP_ANONYMOUS)) {
        uint64_t ret = (uint64_t)vfs_map(file_handle->node, start_addr, aligned_len, prot, flags, offset);
        if (ret == 0) ret = (uint64_t)SYSCALL_FAULT_(ENODEV);
        if ((int64_t)ret < 0) {
            vma_unmap_range(mgr, start_addr, end_addr);
        }
        mm_op_lock_release();
        if (fd_shm_trace_enabled(file_handle) || ((int64_t)ret < 0 && task_shm_trace_enabled()))
        {
            char *path = vfs_get_fullpath(file_handle->node);
            write_serial_fmt("[shm-trace] mmap task=%s fd=%d path=%s len=%llu prot=0x%llx flags=0x%llx off=%llu ret=%lld node=%p type=0x%x fsid=%u handle=%p size=%llu\n",
                             trace_task_name(),
                             fd,
                             path != NULL ? path : "(null)",
                             (unsigned long long)length,
                             (unsigned long long)prot,
                             (unsigned long long)flags,
                             (unsigned long long)offset,
                             (long long)ret,
                             file_handle->node,
                             file_handle->node->type,
                             file_handle->node->fsid,
                             file_handle->node->handle,
                             (unsigned long long)file_handle->node->size);
            free(path);
        }
        if (task_java_trace_enabled())
        {
            uint64_t first = 0;
            uint64_t last = 0;
            bool first_ok = (int64_t)ret >= 0 &&
                            copy_from_user_pagedir(pagedir, &first, (void *)start_addr, sizeof(first));
            bool last_ok = (int64_t)ret >= 0 && aligned_len >= sizeof(last) &&
                           copy_from_user_pagedir(pagedir, &last,
                                                  (void *)(start_addr + aligned_len - sizeof(last)), sizeof(last));
            char *path = vfs_get_fullpath(file_handle->node);
            if (offset == 0xbca000 && aligned_len >= 0x2eb00)
            {
                static constexpr uint64_t BITMAP_WORD_OFFSET = 0x2eaf8;
                static constexpr uint64_t ARCHIVE_FILE_OFFSET = 0xbacef8;
                uint64_t bitmap_word = 0;
                uint64_t archive_word = 0;
                uint64_t small_expected_word = 0;
                uint64_t small_shifted_word = 0;
                uint64_t bitmap_addr = start_addr + BITMAP_WORD_OFFSET;
                uint64_t archive_addr = 0;

                for (vma_t *archive_vma = mgr->vma_list; archive_vma != NULL;
                     archive_vma = archive_vma->vm_next)
                {
                    uint64_t archive_length = archive_vma->vm_end - archive_vma->vm_start;
                    if (archive_vma->vm_type != VMA_TYPE_FILE || archive_vma->vm_fd != fd ||
                        ARCHIVE_FILE_OFFSET < (uint64_t)archive_vma->vm_offset ||
                        ARCHIVE_FILE_OFFSET + sizeof(archive_word) >
                            (uint64_t)archive_vma->vm_offset + archive_length)
                        continue;

                    archive_addr = archive_vma->vm_start + ARCHIVE_FILE_OFFSET - archive_vma->vm_offset;
                    break;
                }

                bool bitmap_ok = copy_from_user_pagedir(pagedir, &bitmap_word, (void *)bitmap_addr,
                                                        sizeof(bitmap_word));
                bool archive_ok = archive_addr != 0 &&
                                  copy_from_user_pagedir(pagedir, &archive_word, (void *)archive_addr,
                                                         sizeof(archive_word));
                size_t small_expected_got =
                    vfs_read(file_handle->node, &small_expected_word, offset + BITMAP_WORD_OFFSET,
                             sizeof(small_expected_word));
                size_t small_shifted_got =
                    vfs_read(file_handle->node, &small_shifted_word, offset + BITMAP_WORD_OFFSET + 0x400,
                             sizeof(small_shifted_word));
                write_serial_fmt("[DEBUG-java-cds] relocation-probe bitmap_ok=%d addr=%llx phys=%llx word=%llx "
                                 "archive_ok=%d addr=%llx phys=%llx word=%llx "
                                 "small_expected_got=%llu word=%llx small_shifted_got=%llu word=%llx\n",
                                 bitmap_ok,
                                 (unsigned long long)bitmap_addr,
                                 (unsigned long long)translate_address(pagedir, bitmap_addr),
                                 (unsigned long long)bitmap_word,
                                 archive_ok,
                                 (unsigned long long)archive_addr,
                                 (unsigned long long)translate_address(pagedir, archive_addr),
                                 (unsigned long long)archive_word,
                                 (unsigned long long)small_expected_got,
                                 (unsigned long long)small_expected_word,
                                 (unsigned long long)small_shifted_got,
                                 (unsigned long long)small_shifted_word);
            }
            write_serial_fmt("[DEBUG-java-cds] file-mmap path=%s addr=%llx len=%llx prot=%llx flags=%llx "
                             "offset=%llx ret=%lld first_ok=%d first=%llx last_ok=%d last=%llx\n",
                             path != NULL ? path : "(null)",
                             (unsigned long long)start_addr,
                             (unsigned long long)aligned_len,
                             (unsigned long long)prot,
                             (unsigned long long)flags,
                             (unsigned long long)offset,
                             (long long)ret,
                             first_ok,
                             (unsigned long long)first,
                             last_ok,
                             (unsigned long long)last);
            free(path);
        }
        trace_slow_mmap_syscall(requested_addr, length, prot, flags, fd, offset, file_handle, ret,
                                bootNanoTime() - trace_start_ns);
        return ret;
    }

    uint64_t pt_flags = prot_to_pte_flags(prot);

    if (!lazy_infoalloc(process, start_addr, aligned_len, pt_flags, flags)) {
        vma_unmap_range(mgr, start_addr, end_addr);
        mm_op_lock_release();
        return SYSCALL_FAULT_(ENOMEM);
    }
    mm_op_lock_release();

    trace_slow_mmap_syscall(requested_addr, length, prot, flags, fd, offset, NULL, start_addr,
                            bootNanoTime() - trace_start_ns);
    return start_addr;

    return addr;
}

sys_(madvise, uint64_t addr, size_t length, int advice)//掩饰一下啦
{
    (void)advice;
    if (length == 0) return 0;
    if ((addr & (PAGE_SIZE - 1)) != 0) return SYSCALL_FAULT_(EINVAL);

    uint64_t aligned_len = 0;
    if (!align_up_u64(length, PAGE_SIZE, &aligned_len)) return SYSCALL_FAULT_(EINVAL);
    if (check_user_overflow(addr, aligned_len)) return SYSCALL_FAULT_(EINVAL);

    return 0;
}

static uint64_t validate_memory_lock_range(uint64_t addr, size_t length)
{
    if (length == 0) return 0;

    uint64_t aligned_len = 0;
    uint64_t page_addr = addr & ~(PAGE_SIZE - 1);
    uint64_t page_offset = addr - page_addr;
    if (!align_up_u64((uint64_t)length + page_offset, PAGE_SIZE, &aligned_len)) return SYSCALL_FAULT_(EINVAL);
    if (check_user_overflow(page_addr, aligned_len)) return SYSCALL_FAULT_(ENOMEM);

    return 0;
}

sys_(mlock, uint64_t addr, size_t length)
{
    return validate_memory_lock_range(addr, length);
}

sys_(munlock, uint64_t addr, size_t length)
{
    return validate_memory_lock_range(addr, length);
}

sys_(mlockall, int flags)
{
    static constexpr int MCL_CURRENT = 1;
    static constexpr int MCL_FUTURE = 2;
    static constexpr int MCL_ONFAULT = 4;

    if ((flags & ~(MCL_CURRENT | MCL_FUTURE | MCL_ONFAULT)) != 0) return SYSCALL_FAULT_(EINVAL);
    return 0;
}

sys_(munlockall)
{
    return 0;
}

sys_(mprotect, uint64_t addr, size_t length, uint64_t prot)
{
    if (length == 0) return 0;

    addr = addr & (~(PAGE_SIZE - 1));
    uint64_t aligned_len = 0;
    if (!align_up_u64(length, PAGE_SIZE, &aligned_len)) return SYSCALL_FAULT_(EINVAL);
    if (check_user_overflow(addr, aligned_len)) return SYSCALL_FAULT_(EFAULT);

    uint64_t start = addr;
    uint64_t end   = addr + aligned_len;
    pcb_t process = get_current_task()->parent_group;
    vma_manager_t *mgr = &process->vma_manager;
    uint64_t pte_flags = prot_to_pte_flags(prot);

    mm_op_lock_acquire();

    uint64_t cursor = start;
    while (cursor < end) {
        vma_t *vma = vma_find(mgr, cursor);
        if (vma == NULL) {
            mm_op_lock_release();
            return SYSCALL_FAULT_(ENOMEM);
        }
        cursor = vma->vm_end < end ? vma->vm_end : end;
    }

    cursor = start;
    while (cursor < end) {
        vma_t *vma = vma_find(mgr, cursor);
        if (vma == NULL) break;

        if (vma->vm_start < start) {
            vma_split(vma, start);
            vma = vma_find(mgr, start);
        }
        if (vma != NULL && vma->vm_end > end) {
            vma_split(vma, end);
        }
        if (vma != NULL) {
            vma->vm_flags &= ~(VMA_READ | VMA_WRITE | VMA_EXEC);
            if (prot & PROT_READ) vma->vm_flags |= VMA_READ;
            if (prot & PROT_WRITE) vma->vm_flags |= VMA_WRITE;
            if (prot & PROT_EXEC) vma->vm_flags |= VMA_EXEC;
            cursor = vma->vm_end;
        }
    }

    for (uint64_t page = start; page < end; page += PAGE_SIZE)
        page_table_update_flags(process->pagedir, page, pte_flags);
    update_lazy_pte_flags(process, start, end, pte_flags);

    mm_op_lock_release();
    return 0;
}

sys_(msync, uint64_t addr, size_t length, int flags)
{
    static constexpr int MS_ASYNC      = 1;
    static constexpr int MS_INVALIDATE = 2;
    static constexpr int MS_SYNC       = 4;
    static constexpr int SUPPORTED     = MS_ASYNC | MS_INVALIDATE | MS_SYNC;

    if ((addr & (PAGE_SIZE - 1)) != 0) return SYSCALL_FAULT_(EINVAL);
    if ((flags & ~SUPPORTED) != 0 || ((flags & MS_ASYNC) != 0 && (flags & MS_SYNC) != 0))
        return SYSCALL_FAULT_(EINVAL);
    if (length == 0) return 0;

    uint64_t aligned_length = 0;
    if (!align_up_u64(length, PAGE_SIZE, &aligned_length) || check_user_overflow(addr, aligned_length))
        return SYSCALL_FAULT_(ENOMEM);

    pcb_t process = get_current_task()->parent_group;
    if (process == NULL) return SYSCALL_FAULT_(ENOMEM);

    uint64_t end = addr + aligned_length;
    uint64_t cursor = addr;
    mm_op_lock_acquire();
    while (cursor < end)
    {
        vma_t *vma = vma_find(&process->vma_manager, cursor);
        if (vma == NULL)
        {
            mm_op_lock_release();
            return SYSCALL_FAULT_(ENOMEM);
        }
        cursor = MIN((uint64_t)vma->vm_end, end);
    }
    mm_op_lock_release();

    // tmpfs and anonfs mappings share their physical pages directly, so there is no separate cache to flush.
    return 0;
}

sys_(munmap, uint64_t addr, size_t size) {
    if (size == 0) return 0;

    addr = addr & (~(PAGE_SIZE - 1));
    uint64_t aligned_size = 0;
    if (!align_up_u64(size, PAGE_SIZE, &aligned_size)) return SYSCALL_FAULT_(EINVAL);
    size = (size_t)aligned_size;

    if (check_user_overflow(addr, size)) { return -EFAULT; }

    uint64_t start = addr;
    uint64_t end   = addr + size;

    vma_manager_t *mgr = &get_current_task()->parent_group->vma_manager;
    if (vma_unmap_range(mgr, start, end) != 0) return SYSCALL_FAULT_(ENOMEM);

    if (task_shm_trace_enabled()) {
        write_serial_fmt("[shm-trace] munmap task=%s addr=%llu len=%llu vm_used=%llu\n", trace_task_name(),
                         (unsigned long long)addr, (unsigned long long)size, (unsigned long long)mgr->vm_used);
    }

    unmap_virtual_page(get_current_task()->parent_group, addr, size);
    unmap_page_range(get_current_directory(), addr, size);
    return 0;
}

sys_(mremap, uint64_t old_addr, uint64_t old_size, uint64_t new_size, uint64_t flags,
         uint64_t new_addr) {
    old_addr = old_addr & (~(PAGE_SIZE - 1));
    new_addr = new_addr & (~(PAGE_SIZE - 1));
    if (!align_up_u64(old_size, PAGE_SIZE, &old_size) ||
        !align_up_u64(new_size, PAGE_SIZE, &new_size))
    {
        return SYSCALL_FAULT_(EINVAL);
    }
    if (check_user_overflow(old_addr, old_size) || check_user_overflow(new_addr, new_size))
        return SYSCALL_FAULT_(EFAULT);

    vma_manager_t *mgr = &get_current_task()->parent_group->vma_manager;

    vma_t *vma = vma_find(mgr, (unsigned long)old_addr);
    if (!vma || vma->vm_start != (unsigned long)old_addr) { return SYSCALL_FAULT_(EINVAL); }

    // 如果新大小更小，直接截断
    if (new_size <= vma->vm_end - vma->vm_start) {
        uint64_t new_end = vma->vm_start + new_size;
        if (new_end < vma->vm_end)
            unmap_page_range(get_current_directory(), new_end, vma->vm_end - new_end);
        vma->vm_end = vma->vm_start + new_size;
        return old_addr;
    }

    // 如果需要扩大，检查是否有足够空间
    if (check_user_overflow(vma->vm_start, new_size)) return SYSCALL_FAULT_(ENOMEM);
    uint64_t new_end = vma->vm_start + new_size;
    if (!vma_find_intersection(mgr, vma->vm_end, new_end)) {
        uint64_t pt_flags = PTE_USER | PTE_PRESENT | PTE_WRITEABLE;

        if (vma->vm_flags & VMA_READ) pt_flags |= PTE_PRESENT;
        if (vma->vm_flags & VMA_WRITE) pt_flags |= PTE_WRITEABLE;
        if (!(vma->vm_flags & VMA_EXEC)) pt_flags |= PTE_NO_EXECUTE;

        uint64_t old_end = vma->vm_end;
        for (uint64_t page = old_end; page < new_end; page += PAGE_SIZE) {
            uint64_t frame = alloc_frames(1);
            if (frame == 0) {
                unmap_page_range(get_current_directory(), old_end, page - old_end);
                return SYSCALL_FAULT_(ENOMEM);
            }
            memset(phys_to_virt(frame), 0, PAGE_SIZE);
            page_map_to(get_current_directory(), page, frame, pt_flags | PTE_FRAME_ALLOCATED);
        }

        vma->vm_end = new_end;
        mgr->vm_used += new_end - old_end;
        return old_addr;
    }

    if (flags & MREMAP_MAYMOVE) {
        if (flags & MREMAP_FIXED) {
            if (new_addr == 0 || check_user_overflow(new_addr, new_size)) return SYSCALL_FAULT_(EINVAL);
        }

        // 简单的地址分配策略：从高地址开始
        uint64_t start_addr = (flags & MREMAP_FIXED) ? new_addr : 0;
        if (flags & MREMAP_FIXED) {
            if (start_addr < USER_MMAP_START || start_addr >= USER_BRK_START ||
                new_size > USER_BRK_START - start_addr) {
                return SYSCALL_FAULT_(ENOMEM);
            }
            if (vma_find_intersection(mgr, start_addr, start_addr + new_size))
                return SYSCALL_FAULT_(ENOMEM);
        } else {
            start_addr = find_user_mmap_range(get_current_task()->parent_group, USER_MMAP_START, new_size);
            if (start_addr == 0) return SYSCALL_FAULT_(ENOMEM);
        }

        vma_t *new_vma = vma_alloc();
        if (!new_vma) return SYSCALL_FAULT_(ENOMEM);

        new_vma->vm_flags = vma->vm_flags;
        new_vma->vm_type = vma->vm_type;
        new_vma->vm_fd = vma->vm_fd;
        new_vma->vm_offset = vma->vm_offset;
        new_vma->shm_id = vma->shm_id;
        new_vma->vm_name = vma->vm_name ? strdup(vma->vm_name) : NULL;
        if (vma->vm_name != NULL && new_vma->vm_name == NULL) {
            vma_free(new_vma);
            return SYSCALL_FAULT_(ENOMEM);
        }
        new_vma->vm_start = start_addr;
        new_vma->vm_end   = start_addr + new_size;

        if (vma_insert(mgr, new_vma) != 0) {
            vma_free(new_vma);
            return SYSCALL_FAULT_(ENOMEM);
        }

        uint64_t pt_flags = PTE_USER | PTE_PRESENT | PTE_WRITEABLE;

        if (new_vma->vm_flags & VMA_READ) pt_flags |= PTE_PRESENT;
        if (new_vma->vm_flags & VMA_WRITE) pt_flags |= PTE_WRITEABLE;
        if (!(new_vma->vm_flags & VMA_EXEC)) pt_flags |= PTE_NO_EXECUTE;

        uint64_t copy_size = MIN(old_size, new_size);
        for (uint64_t offset = 0; offset < new_size; offset += PAGE_SIZE) {
            uint64_t frame = alloc_frames(1);
            if (frame == 0) {
                vma_remove(mgr, new_vma);
                vma_free(new_vma);
                unmap_page_range(get_current_directory(), start_addr, offset);
                return SYSCALL_FAULT_(ENOMEM);
            }
            memset(phys_to_virt(frame), 0, PAGE_SIZE);

            if (offset < copy_size) {
                uint64_t old_phys = translate_address(get_current_directory(), old_addr + offset);
                if (old_phys != 0) {
                    size_t bytes = (size_t)MIN(PAGE_SIZE, copy_size - offset);
                    memcpy(phys_to_virt(frame), phys_to_virt(old_phys & PTE_ADDR_MASK), bytes);
                }
            }
            page_map_to(get_current_directory(), start_addr + offset, frame, pt_flags | PTE_FRAME_ALLOCATED);
        }

        sys_munmap(old_addr, old_size, 0, 0, 0, 0, regs);
        return start_addr;
    }

    return (uint64_t)-ENOMEM;
}

sys_(getcwd, char *buffer, size_t length)
{
    if (unlikely(buffer == NULL)) return SYSCALL_FAULT_(EINVAL);
    if (unlikely(length == 0)) return 0;
    if (!user_range_mapped(current_user_pagedir(), buffer, length)) return SYSCALL_FAULT_(EFAULT);

    tcb_t  process  = get_current_task();
    char  *cwd      = vfs_get_fullpath(process->cwd);
    if (unlikely(cwd == NULL)) return SYSCALL_FAULT_(ENOENT);

    size_t cwd_leng = strlen(cwd);
    size_t copy_len = cwd_leng;
    if (copy_len >= length) copy_len = length - 1;
    if (!copy_to_user_pagedir(current_user_pagedir(), buffer, cwd, copy_len) ||
        !copy_to_user_pagedir(current_user_pagedir(), buffer + copy_len, "", 1))
    {
        free(cwd);
        return SYSCALL_FAULT_(EFAULT);
    }
    free(cwd);
    return copy_len;
}

static uint64_t set_current_cwd(vfs_node_t node, char *normalized_path)
{
    if (node == NULL || normalized_path == NULL) return SYSCALL_FAULT_(EINVAL);
    if (!(node->type & file_dir)) return SYSCALL_FAULT_(ENOTDIR);

    tcb_t current = get_current_task();
    if (current->cwd != NULL) vfs_close(current->cwd);
    current->cwd = node;

    if (current->str_cwd != NULL) free(current->str_cwd);
    current->str_cwd = normalized_path;
    return 0;
}

sys_(chdir, char *s)
{
    if (unlikely(s == NULL)) return SYSCALL_FAULT_(EINVAL);
    tcb_t current = get_current_task();

    char *user_path = NULL;
    int copy_ret = copy_string_from_user(&user_path, s, USER_PATH_MAX);
    if (copy_ret < 0) return SYSCALL_FAULT_((int)-copy_ret);

    char *path;
    char *bpath = NULL;
    if (user_path[0] == '/') { path = strdup(user_path); }
    else
    {
        bpath = vfs_get_fullpath(current->cwd);
        path  = pathacat(bpath, user_path);
    }
    free(user_path);

    if (unlikely(path == NULL))
    {
        free(bpath);
        return SYSCALL_FAULT_(ENOMEM);
    }

    char *normalized_path = normalize_path(path);
    free(path);
    free(bpath);

    if (unlikely(normalized_path == NULL)) { return SYSCALL_FAULT_(ENOMEM); }

    vfs_node_t node;
    if ((node = vfs_open(normalized_path)) == NULL)
    {
        free(normalized_path);
        return SYSCALL_FAULT_(ENOENT);
    }

    uint64_t ret = set_current_cwd(node, normalized_path);
    if ((int64_t)ret < 0)
    {
        vfs_close(node);
        free(normalized_path);
    }
    return ret;
}

sys_(fchdir, int fd)
{
    if (unlikely(fd < 0)) return SYSCALL_FAULT_(EBADF);

    pcb_t process = get_current_task()->parent_group;
    if (process == NULL || process->file_open == NULL) return SYSCALL_FAULT_(EBADF);

    fd_file_handle *handle = (fd_file_handle *)queue_get(process->file_open, fd);
    if (handle == NULL || handle->node == NULL) return SYSCALL_FAULT_(EBADF);
    if (!(handle->node->type & file_dir)) return SYSCALL_FAULT_(ENOTDIR);

    char *normalized_path = vfs_get_fullpath(handle->node);
    if (unlikely(normalized_path == NULL)) return SYSCALL_FAULT_(ENOENT);

    if (!vfs_retain(handle->node))
    {
        free(normalized_path);
        return SYSCALL_FAULT_(EBADF);
    }
    return set_current_cwd(handle->node, normalized_path);
}

sys_(exit_group, int exit_code)
{
    pcb_t exit_process = get_current_task()->parent_group;
    write_serial_fmt("task: Process %s exit with code %d.\n", exit_process->name, exit_code);
    close_interrupt;//applets 已经走到这个
    kill_proc(exit_process, exit_code,
              true); // 子进程调用，is_zombie = true，不能在child_pcb中删除当前进程
    open_interrupt;
    scheduler_yield();
    cpu_hlt;
}

static int poll_node_events(vfs_node_t node, short events)
{
    if (node == NULL) return -EBADF;

    extern vfs_callback_t fs_callbacks[256];

    uint32_t wanted = poll_to_epoll_comp(events);//转换
    if (events & POLLIN) wanted |= EPOLLIN;
    if (events & POLLOUT) wanted |= EPOLLOUT;//保险，其实已经有了喵

    if (node->type & file_epoll)
    {
        errno_t ret = vfs_poll(node, wanted);
        if (ret < 0) return 0;
        return (int)epoll_to_poll_comp((uint32_t)ret) &
               (events | POLLERR | POLLHUP | POLLNVAL | POLLRDHUP);
    }

    if (fs_callbacks[node->fsid]->poll == (void *)empty)//empty怎么又好几个实现以前
    {
        if (node->type & (file_stream | file_pipe | file_socket | file_anon | file_ptmx | file_pts))
            return 0;//这些

        int out = 0;
        if (events & POLLIN) out |= POLLIN;
        if (events & POLLOUT) out |= POLLOUT;
        return out;
    }

    errno_t ret = vfs_poll(node, wanted);//嗯嗯
    if (ret < 0) return 0;

    return (int)epoll_to_poll_comp((uint32_t)ret) &
           (events | POLLERR | POLLHUP | POLLNVAL | POLLRDHUP);//反过来
}//大坑

static uint64_t poll_kernel_fds(struct pollfd *fds_user, size_t nfds, uint64_t timeout_ns, bool infinite_timeout)
{
    auto scan_ready = [fds_user, nfds]() {
        int ready = 0;
        for (size_t i = 0; i < nfds; i++)
        {
            fds_user[i].revents = 0;
            if (fds_user[i].fd < 0) continue;

            fd_file_handle *handle =
                (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fds_user[i].fd);
            if (handle == NULL)
            {
                fds_user[i].revents = POLLNVAL;
                ready++;
                continue;
            }

            vfs_node_t node = handle->node;
            int revents = (int)poll_node_events(node, fds_user[i].events);
            if (revents > 0)
            {
                fds_user[i].revents = (short)revents;
                ready++;
            }
        }
        return ready;
    };

    int      ready      = 0;
    uint64_t start_time = nanoTime();
    uint64_t seen_generation = poll_event_generation();
    bool     sigexit    = false;

    do
    {
        ready = scan_ready();

        sigexit = signals_pending_quick(get_current_task());

        if (ready > 0 || sigexit) break;
        if (!infinite_timeout && timeout_ns == 0) break;

        poll_wait_slice(start_time, timeout_ns, infinite_timeout, &seen_generation);
    } while (infinite_timeout || (nanoTime() - start_time) < timeout_ns);

    close_interrupt;

    if (trace_xfce_task())
    {
        write_serial_fmt("[xfce-trace] sys:poll-scan task=%s nfds=%llu timeout=%lld ready=%d elapsed=%llu",
                         trace_task_name(),
                         (unsigned long long)nfds,
                         infinite_timeout ? -1LL : (long long)(timeout_ns / 1000000ULL),
                         ready,
                         (unsigned long long)(nanoTime() - start_time));
        size_t sample = MIN(nfds, (size_t)4);
        for (size_t i = 0; i < sample; i++)
            write_serial_fmt(" fd%llu=%d ev=0x%x rev=0x%x",
                             (unsigned long long)i,
                             fds_user[i].fd,
                             (unsigned)(uint16_t)fds_user[i].events,
                             (unsigned)(uint16_t)fds_user[i].revents);
        write_serial_fmt("\n");
    }

    if (!ready && sigexit) return (size_t)-EINTR;
    return ready;
}

static epoll_file_t *epoll_from_fd(int epfd)
{
    if (epfd < 0) return NULL;
    pcb_t process = get_current_task()->parent_group;
    if (process == NULL || process->file_open == NULL) return NULL;

    fd_file_handle *handle = (fd_file_handle *)queue_get(process->file_open, epfd);
    if (handle == NULL || handle->node == NULL || !(handle->node->type & file_epoll)) return NULL;
    return (epoll_file_t *)handle->node->handle;
}

static epoll_watch_t *epoll_find_watch_fd_locked(epoll_file_t *ep, int fd, lock_node **found_node)
{
    if (ep == NULL || ep->watches == NULL) return NULL;

    queue_foreach(ep->watches, node)
    {
        epoll_watch_t *watch = (epoll_watch_t *)node->data;
        if (watch != NULL && watch->fd == fd)
        {
            if (found_node != NULL) *found_node = node;
            return watch;
        }
    }
    if (found_node != NULL) *found_node = NULL;
    return NULL;
}

static uint32_t epoll_expand_event_aliases(uint32_t events)
{
    if (events & EPOLLIN) events |= EPOLLRDNORM;
    if (events & EPOLLRDNORM) events |= EPOLLIN;
    if (events & EPOLLOUT) events |= EPOLLWRNORM;
    if (events & EPOLLWRNORM) events |= EPOLLOUT;
    return events;
}

static uint32_t epoll_query_events(uint32_t events)
{
    return epoll_expand_event_aliases(events) | EPOLLERR | EPOLLHUP | EPOLLNVAL | EPOLLRDHUP;
}

static uint32_t epoll_filter_ready_events(uint32_t requested, uint32_t ready)
{
    uint32_t out = ready & (requested | EPOLLERR | EPOLLHUP | EPOLLNVAL | EPOLLRDHUP);
    if ((requested & EPOLLIN) && (ready & EPOLLRDNORM)) out |= EPOLLIN;
    if ((requested & EPOLLRDNORM) && (ready & EPOLLIN)) out |= EPOLLRDNORM;
    if ((requested & EPOLLOUT) && (ready & EPOLLWRNORM)) out |= EPOLLOUT;
    if ((requested & EPOLLWRNORM) && (ready & EPOLLOUT)) out |= EPOLLWRNORM;
    return out;
}

static int epoll_poll_node(vfs_node_t node, uint32_t events, uint32_t *revents)
{
    if (revents == NULL) return -EINVAL;
    *revents = 0;
    if (node == NULL) return -EBADF;

    extern vfs_callback_t fs_callbacks[256];
    if (node->type & file_epoll)
    {
        errno_t ret = vfs_poll(node, epoll_query_events(events));
        if (ret < 0)
        {
            *revents = 0;
            return 0;
        }
        *revents = (uint32_t)ret;
        return 0;
    }

    if (fs_callbacks[node->fsid]->poll == (void *)empty)
    {
        *revents = 0;
        return 0;
    }

    uint32_t wanted = epoll_query_events(events);
    errno_t ret = vfs_poll(node, wanted);
    if(ret<0)
    {
        *revents=0;//重要的，这tm是指针
        return 0;
    }
    *revents = (uint32_t)ret;
    return 0;
}

static int epoll_poll_fd(int fd, uint32_t events, uint32_t *revents)
{
    if (revents == NULL) return -EINVAL;
    *revents = 0;
    if (fd < 0) return -EBADF;

    pcb_t process = get_current_task()->parent_group;
    if (process == NULL || process->file_open == NULL) return -EBADF;

    fd_file_handle *handle = (fd_file_handle *)queue_get(process->file_open, fd);
    if (handle == NULL || handle->node == NULL) return -EBADF;

    return epoll_poll_node(handle->node, events, revents);
}

static fd_file_handle *epoll_watch_handle(epoll_watch_t *watch)
{
    return watch != NULL ? (fd_file_handle *)watch->handle : NULL;
}

uint32_t epoll_file_poll(epoll_file_t *ep, uint32_t events)
{
    if (ep == NULL || ep->watches == NULL) return EPOLLERR;
    if ((events & (EPOLLIN | EPOLLRDNORM)) == 0) return 0;

    uint32_t out = 0;
    spin_lock(&ep->watches->lock);
    queue_foreach(ep->watches, node)
    {
        epoll_watch_t *watch = (epoll_watch_t *)node->data;
        fd_file_handle *handle = epoll_watch_handle(watch);
        if (handle == NULL) continue;

        uint32_t revents = 0;
        int poll_ret = epoll_poll_node(handle->node, watch->event.events, &revents);
        if (poll_ret < 0) revents = EPOLLERR;
        revents = epoll_filter_ready_events(watch->event.events, revents);
        if (revents == 0) continue;

        out = EPOLLIN | EPOLLRDNORM;
        break;
    }
    spin_unlock(&ep->watches->lock);
    return out;
}

void epoll_watch_free(epoll_watch_t *watch)
{
    if (watch == NULL) return;
    fd_file_handle *handle = epoll_watch_handle(watch);
    if (handle != NULL)
    {
        vfs_close(handle->node);
        free(handle);
    }
    free(watch);
}

static void epoll_free_file(epoll_file_t *ep)
{
    if (ep == NULL) return;
    if (ep->watches != NULL)
    {
        while (true)
        {
            epoll_watch_t *watch = (epoll_watch_t *)queue_dequeue(ep->watches);
            if (watch == NULL) break;
            epoll_watch_free(watch);
        }
        queue_destroy(ep->watches);
    }
    free(ep);
}

static void epoll_close_node(vfs_node_t node)
{
    if (node == NULL || !(node->type & file_epoll)) return;
    epoll_free_file((epoll_file_t *)node->handle);
    node->handle = NULL;
}

static uint64_t epoll_create_common(int flags)
{
    if ((flags & ~EPOLL_CLOEXEC) != 0) return SYSCALL_FAULT_(EINVAL);

    epoll_file_t *ep = (epoll_file_t *)calloc(1, sizeof(epoll_file_t));
    if (ep == NULL) return SYSCALL_FAULT_(ENOMEM);
    ep->lock = SPIN_INIT;
    ep->watches = queue_init();
    if (ep->watches == NULL)
    {
        free(ep);
        return SYSCALL_FAULT_(ENOMEM);
    }

    vfs_node_t node = vfs_node_alloc(NULL, "anon_epoll");
    if (node == NULL)
    {
        epoll_free_file(ep);
        return SYSCALL_FAULT_(ENOMEM);
    }
    node->type = file_epoll;
    node->handle = ep;
    node->fsid = 0;
    node->size = 0;
    node->refcount = 1;

    fd_file_handle *fd_handle = (fd_file_handle *)calloc(1, sizeof(fd_file_handle));
    if (fd_handle == NULL)
    {
        epoll_close_node(node);
        free(node->name);
        free(node);
        return SYSCALL_FAULT_(ENOMEM);
    }
    fd_handle->node = node;
    fd_handle->flags = flags & EPOLL_CLOEXEC ? O_CLOEXEC : 0;
    node->flags = fd_handle->flags;

    int fd = (int)queue_enqueue_lowest(get_current_task()->parent_group->file_open, fd_handle);
    if (fd < 0)
    {
        epoll_close_node(node);
        free(node->name);
        free(node);
        free(fd_handle);
        return SYSCALL_FAULT_(EMFILE);
    }

    fd_handle->fd = fd;
    return fd;
}

sys_(epoll_create, int size)
{
    if (size <= 0) return SYSCALL_FAULT_(EINVAL);
    return epoll_create_common(0);
}

sys_(epoll_create1, int flags)
{
    return epoll_create_common(flags);
}

sys_(epoll_ctl, int epfd, int op, int fd, struct epoll_event *event)
{
    epoll_file_t *ep = epoll_from_fd(epfd);
    if (ep == NULL) return SYSCALL_FAULT_(EBADF);
    if (fd < 0 || fd == epfd) return SYSCALL_FAULT_(EINVAL);

    pcb_t process = get_current_task()->parent_group;
    fd_file_handle *target = (fd_file_handle *)queue_get(process->file_open, fd);
    if (target == NULL || target->node == NULL) return SYSCALL_FAULT_(EBADF);

    struct epoll_event kev = {};
    if (op != EPOLL_CTL_DEL)
    {
        if (event == NULL) return SYSCALL_FAULT_(EFAULT);
        if (!copy_from_user_pagedir(current_user_pagedir(), &kev, event, sizeof(kev)))
            return SYSCALL_FAULT_(EFAULT);
    }

    if (trace_xfce_task())
        write_serial_fmt("[xfce-trace] sys:epoll_ctl task=%s epfd=%d op=%d fd=%d events=0x%x data=0x%llx\n",
                         trace_task_name(),
                         epfd,
                         op,
                         fd,
                         (unsigned)kev.events,
                         (unsigned long long)kev.data.u64);

    epoll_watch_t *new_watch = NULL;
    if (op == EPOLL_CTL_ADD)
    {
        new_watch = (epoll_watch_t *)calloc(1, sizeof(epoll_watch_t));
        if (new_watch == NULL) return SYSCALL_FAULT_(ENOMEM);
        new_watch->fd = fd;
        fd_file_handle *watch_handle = fd_dup(target);
        if (watch_handle == NULL)
        {
            free(new_watch);
            return SYSCALL_FAULT_(ENOMEM);
        }
        watch_handle->fd = (size_t)-1;
        new_watch->handle = watch_handle;
        new_watch->event = kev;
    }

    spin_lock(&ep->lock);
    switch (op)
    {
    case EPOLL_CTL_ADD:
    {
        spin_lock(&ep->watches->lock);
        epoll_watch_t *existing = epoll_find_watch_fd_locked(ep, fd, NULL);
        spin_unlock(&ep->watches->lock);
        if (existing != NULL)
        {
            spin_unlock(&ep->lock);
            epoll_watch_free(new_watch);
            return SYSCALL_FAULT_(EEXIST);
        }
        if (lock_queue_enqueue(ep->watches, new_watch) == (size_t)-1)
        {
            spin_unlock(&ep->lock);
            epoll_watch_free(new_watch);
            return SYSCALL_FAULT_(ENOMEM);
        }
        spin_unlock(&ep->lock);
        return 0;
    }
    case EPOLL_CTL_MOD:
    {
        spin_lock(&ep->watches->lock);
        epoll_watch_t *watch = epoll_find_watch_fd_locked(ep, fd, NULL);
        if (watch != NULL) watch->event = kev;
        spin_unlock(&ep->watches->lock);
        spin_unlock(&ep->lock);
        if (watch == NULL) return SYSCALL_FAULT_(ENOENT);
        return 0;
    }
    case EPOLL_CTL_DEL:
    {
        spin_lock(&ep->watches->lock);
        lock_node *found_node = NULL;
        epoll_watch_t *watch = epoll_find_watch_fd_locked(ep, fd, &found_node);
        epoll_watch_t *removed =
            watch != NULL ? (epoll_watch_t *)queue_remove_node_locked(ep->watches, found_node) : NULL;
        spin_unlock(&ep->watches->lock);
        spin_unlock(&ep->lock);
        if (removed == NULL) return SYSCALL_FAULT_(ENOENT);
        epoll_watch_free(removed);
        return 0;
    }
    default:
        spin_unlock(&ep->lock);
        return SYSCALL_FAULT_(EINVAL);
    }
}

static uint64_t epoll_wait_common(epoll_file_t *ep, struct epoll_event *events, int maxevents, uint64_t timeout_ns,
                                  bool infinite_timeout, const sigset_t *temporary_mask)
{
    sigset_t original_mask = 0;
    bool mask_installed = false;
    if (temporary_mask != NULL)
    {
        int mask_ret = signal_setmask(SIG_SETMASK, temporary_mask, &original_mask);
        if (mask_ret < 0) return SYSCALL_FAULT_(-mask_ret);
        mask_installed = true;
    }

    uint64_t start_time = nanoTime();
    uint64_t seen_generation = poll_event_generation();
    int ready = 0;

    do
    {
        ready = 0;
        spin_lock(&ep->watches->lock);
        queue_foreach(ep->watches, node)
        {
            if (ready >= maxevents) break;
            epoll_watch_t *watch = (epoll_watch_t *)node->data;
            fd_file_handle *handle = epoll_watch_handle(watch);
            if (handle == NULL) continue;

            uint32_t revents = 0;
            int poll_ret = epoll_poll_node(handle->node, watch->event.events, &revents);
            if (poll_ret < 0) revents = EPOLLERR;
            revents = epoll_filter_ready_events(watch->event.events, revents);
            if (revents == 0) continue;

            struct epoll_event out = watch->event;
            out.events = revents;
            if (!copy_to_user_pagedir(current_user_pagedir(), &events[ready], &out, sizeof(out)))
            {
                spin_unlock(&ep->watches->lock);
                return SYSCALL_FAULT_(EFAULT);
            }
            ready++;
        }
        spin_unlock(&ep->watches->lock);

        if (ready > 0) break;
        if (signals_pending_quick(get_current_task()))
        {
            ready = -EINTR;
            break;
        }
        if (!infinite_timeout && timeout_ns == 0) break;

        poll_wait_slice(start_time, timeout_ns, infinite_timeout, &seen_generation);
    } while (infinite_timeout || (nanoTime() - start_time) < timeout_ns);

    if (mask_installed) signal_setmask(SIG_SETMASK, &original_mask, NULL);
    return ready;
}

sys_(epoll_wait, int epfd, struct epoll_event *events, int maxevents, int timeout)
{
    epoll_file_t *ep = epoll_from_fd(epfd);
    if (ep == NULL) return SYSCALL_FAULT_(EBADF);
    if (events == NULL || maxevents <= 0) return SYSCALL_FAULT_(EINVAL);

    uint64_t timeout_ns = timeout < 0 ? 0 : (uint64_t)timeout * 1000000ULL;
    uint64_t start_time = nanoTime();
    uint64_t ret = epoll_wait_common(ep, events, maxevents, timeout_ns, timeout < 0, NULL);

    if (trace_xfce_task())
        write_serial_fmt("[xfce-trace] sys:epoll_wait task=%s epfd=%d max=%d timeout=%d ready=%d elapsed=%llu\n",
                         trace_task_name(),
                         epfd,
                         maxevents,
                         timeout,
                         (int)ret,
                         (unsigned long long)(nanoTime() - start_time));

    return ret;
}

sys_(epoll_pwait, int epfd, struct epoll_event *events, int maxevents, int timeout, sigset_t *sigmask, size_t sigsetsize)
{
    epoll_file_t *ep = epoll_from_fd(epfd);
    if (ep == NULL) return SYSCALL_FAULT_(EBADF);
    if (events == NULL || maxevents <= 0) return SYSCALL_FAULT_(EINVAL);
    if (sigmask != NULL && sigsetsize < sizeof(sigset_t)) return SYSCALL_FAULT_(EINVAL);

    sigset_t temporary_mask = 0;
    if (sigmask != NULL && !copy_from_user_pagedir(current_user_pagedir(), &temporary_mask, sigmask, sizeof(temporary_mask)))
        return SYSCALL_FAULT_(EFAULT);

    uint64_t timeout_ns = timeout < 0 ? 0 : (uint64_t)timeout * 1000000ULL;
    return epoll_wait_common(ep, events, maxevents, timeout_ns, timeout < 0,
                             sigmask != NULL ? &temporary_mask : NULL);
}

sys_(epoll_pwait2, int epfd, struct epoll_event *events, int maxevents, const struct timespec *timeout,
     const sigset_t *sigmask, size_t sigsetsize)
{
    epoll_file_t *ep = epoll_from_fd(epfd);
    if (ep == NULL) return SYSCALL_FAULT_(EBADF);
    if (events == NULL || maxevents <= 0) return SYSCALL_FAULT_(EINVAL);
    if (sigmask != NULL && sigsetsize < sizeof(sigset_t)) return SYSCALL_FAULT_(EINVAL);

    uint64_t timeout_ns = 0;
    bool infinite_timeout = timeout == NULL;
    if (timeout != NULL)
    {
        struct timespec ktimeout = {};
        if (!copy_from_user_pagedir(current_user_pagedir(), &ktimeout, timeout, sizeof(ktimeout)))
            return SYSCALL_FAULT_(EFAULT);
        if (!checked_timespec_to_ns(&ktimeout, &timeout_ns)) return SYSCALL_FAULT_(EINVAL);
    }

    sigset_t temporary_mask = 0;
    if (sigmask != NULL && !copy_from_user_pagedir(current_user_pagedir(), &temporary_mask, sigmask, sizeof(temporary_mask)))
        return SYSCALL_FAULT_(EFAULT);

    return epoll_wait_common(ep, events, maxevents, timeout_ns, infinite_timeout,
                             sigmask != NULL ? &temporary_mask : NULL);
}

sys_(poll, struct pollfd *fds_user, size_t nfds, int timeout)
{
    uint64_t timeout_ns = 0;
    bool infinite_timeout = false;
    if (!poll_timeout_ms_to_ns(timeout, &timeout_ns, &infinite_timeout)) return SYSCALL_FAULT_(EINVAL);

    if (nfds == 0)
        return poll_empty_wait_ns(timeout_ns, infinite_timeout);
    if (fds_user == NULL) return SYSCALL_FAULT_(EFAULT);
    if (nfds > USER_POLL_MAX) return SYSCALL_FAULT_(EINVAL);

    size_t fds_bytes = 0;
    if (!checked_mul_size(nfds, sizeof(struct pollfd), &fds_bytes)) return SYSCALL_FAULT_(EFAULT);
    struct pollfd *fds = (struct pollfd *)malloc(fds_bytes);
    if (fds == NULL) return SYSCALL_FAULT_(ENOMEM);
    if (!copy_from_user_pagedir(current_user_pagedir(), fds, fds_user, fds_bytes))
    {
        free(fds);
        return SYSCALL_FAULT_(EFAULT);
    }

    uint64_t ret = poll_kernel_fds(fds, nfds, timeout_ns, infinite_timeout);
    if (trace_xfce_task())
        write_serial_fmt("[xfce-trace] sys:poll task=%s nfds=%llu timeout=%lld ret=%lld\n",
                         trace_task_name(),
                         (unsigned long long)nfds,
                         (long long)timeout,
                         (long long)ret);
    if ((int64_t)ret >= 0 && !copy_to_user_pagedir(current_user_pagedir(), fds_user, fds, fds_bytes))
    {
        free(fds);
        return SYSCALL_FAULT_(EFAULT);
    }

    free(fds);
    return ret;
}

sys_(ppoll, struct pollfd *fds_user, size_t nfds, const struct timespec *timeout,
     const sigset_t *sigmask, size_t sigsetsize)//万恶之源
{
    if (nfds > USER_POLL_MAX) return SYSCALL_FAULT_(EINVAL);

    page_directory_t *pagedir = current_user_pagedir();

    uint64_t timeout_ns = 0;
    bool infinite_timeout = timeout == NULL;
    if (timeout != NULL)
    {
        struct timespec ktimeout = {};
        if (!copy_from_user_pagedir(pagedir, &ktimeout, timeout, sizeof(ktimeout)))
            return SYSCALL_FAULT_(EFAULT);
        if (!checked_timespec_to_ns(&ktimeout, &timeout_ns))
            return SYSCALL_FAULT_(EINVAL);

    }

    sigset_t origmask = 0;
    bool mask_installed = false;
    if (sigmask != NULL)
    {
        if (sigsetsize < sizeof(sigset_t))
            return SYSCALL_FAULT_(EINVAL);

        sigset_t requested_mask = 0;
        if (!copy_from_user_pagedir(pagedir, &requested_mask, sigmask, sizeof(requested_mask)))
            return SYSCALL_FAULT_(EFAULT);

        int mask_ret = signal_setmask(SIG_SETMASK, &requested_mask, &origmask);
        if (mask_ret < 0)
            return SYSCALL_FAULT_(-mask_ret);
        mask_installed = true;
    }

    if (nfds == 0)
    {
        uint64_t ret = poll_empty_wait_ns(timeout_ns, infinite_timeout);
        if (mask_installed) signal_setmask(SIG_SETMASK, &origmask, NULL);
        return ret;
    }
    if (fds_user == NULL)
    {
        if (mask_installed) signal_setmask(SIG_SETMASK, &origmask, NULL);
        return SYSCALL_FAULT_(EFAULT);
    }

    size_t fds_bytes = 0;
    if (!checked_mul_size(nfds, sizeof(struct pollfd), &fds_bytes))
    {
        if (mask_installed) signal_setmask(SIG_SETMASK, &origmask, NULL);
        return SYSCALL_FAULT_(EFAULT);
    }

    struct pollfd *fds = (struct pollfd *)malloc(fds_bytes);
    if (fds == NULL)
    {
        if (mask_installed) signal_setmask(SIG_SETMASK, &origmask, NULL);
        return SYSCALL_FAULT_(ENOMEM);
    }
    if (!copy_from_user_pagedir(pagedir, fds, fds_user, fds_bytes))
    {
        free(fds);
        if (mask_installed) signal_setmask(SIG_SETMASK, &origmask, NULL);
        return SYSCALL_FAULT_(EFAULT);
    }

    uint64_t ret = poll_kernel_fds(fds, nfds, timeout_ns, infinite_timeout);
    if (trace_xfce_task())
        write_serial_fmt("[xfce-trace] sys:ppoll task=%s nfds=%llu timeout_ns=%llu timeout_ms=%lld ret=%lld\n",
                         trace_task_name(),
                         (unsigned long long)nfds,
                         (unsigned long long)timeout_ns,
                         infinite_timeout ? -1LL : (long long)(timeout_ns / 1000000ULL),
                         (long long)ret);

    if (mask_installed) signal_setmask(SIG_SETMASK, &origmask, NULL);

    if ((int64_t)ret >= 0 && !copy_to_user_pagedir(pagedir, fds_user, fds, fds_bytes))
    {
        free(fds);
        return SYSCALL_FAULT_(EFAULT);
    }

    free(fds);
    return ret;
}

static bool sched_target_home_cpu(int tid, size_t *home_cpu)
{
    if (tid < 0 || home_cpu == NULL) return false;

    tcb_t current = get_current_task();
    if (tid == 0 || (current != NULL && current->tid == (size_t)tid))
    {
        if (current == NULL || current->parent_group == NULL) return false;
        *home_cpu = current->parent_group->home_cpu;
        return true;
    }

    if (pcb_group_queue == NULL) return false;

    bool found = false;
    spin_lock(&pcb_group_queue->lock);
    queue_foreach(pcb_group_queue, node)
    {
        pcb_t process = (pcb_t)node->data;
        if (process == NULL || process->thread_queue == NULL || process->status == DEATH || process->status == OUT ||
            process->status == ZOMBIE)
            continue;

        spin_lock(&process->thread_queue->lock);
        queue_foreach(process->thread_queue, thread_node)
        {
            tcb_t thread = (tcb_t)thread_node->data;
            if (thread == NULL || thread->tid != (size_t)tid || thread->status == DEATH || thread->status == OUT)
                continue;
            *home_cpu = process->home_cpu;
            found = true;
            break;
        }
        spin_unlock(&process->thread_queue->lock);
        if (found) break;
    }
    spin_unlock(&pcb_group_queue->lock);
    return found;
}

static size_t sched_affinity_bytes()
{
    size_t bits_per_word = sizeof(unsigned long) * 8;
    size_t words = (get_cpu_num() + bits_per_word - 1) / bits_per_word;
    return (words != 0 ? words : 1) * sizeof(unsigned long);
}

sys_(sched_getaffinity, int pid, size_t cpusetsize, void *mask)
{
    if (cpusetsize == 0 || mask == NULL) return SYSCALL_FAULT_(EINVAL);
    if (pid < 0) return SYSCALL_FAULT_(ESRCH);

    size_t cpu_id = TASK_CPU_UNASSIGNED;
    if (!sched_target_home_cpu(pid, &cpu_id)) return SYSCALL_FAULT_(ESRCH);

    size_t mask_bytes = sched_affinity_bytes();
    if (cpusetsize < mask_bytes) return SYSCALL_FAULT_(EINVAL);

    uint8_t *kbuf = (uint8_t *)calloc(1, mask_bytes);
    if (kbuf == NULL) return SYSCALL_FAULT_(ENOMEM);
    if (cpu_id < get_cpu_num())
    {
        kbuf[cpu_id / 8] = (uint8_t)(1U << (cpu_id % 8));
    }
    else
    {
        for (size_t cpu = 0; cpu < get_cpu_num(); cpu++) kbuf[cpu / 8] |= (uint8_t)(1U << (cpu % 8));
    }
    bool ok = copy_to_user_pagedir(current_user_pagedir(), mask, kbuf, mask_bytes);
    free(kbuf);
    return ok ? mask_bytes : SYSCALL_FAULT_(EFAULT);
}

sys_(getcpu, uint32_t *cpu, uint32_t *node, void *cache)
{
    (void)cache;

    PROCESSOR_INFO *current_cpu = get_current_cpu();
    uint32_t cpu_id = 0;
    bool found = false;
    for (size_t index = 0; index < get_cpu_num(); index++)
    {
        if (get_cpu(index) != current_cpu) continue;
        cpu_id = (uint32_t)index;
        found = true;
        break;
    }
    if (!found) return SYSCALL_FAULT_(ENODEV);

    page_directory_t *pagedir = current_user_pagedir();
    if (cpu != NULL && !copy_to_user_pagedir(pagedir, cpu, &cpu_id, sizeof(cpu_id)))
        return SYSCALL_FAULT_(EFAULT);

    uint32_t node_id = 0;
    if (node != NULL && !copy_to_user_pagedir(pagedir, node, &node_id, sizeof(node_id)))
        return SYSCALL_FAULT_(EFAULT);
    return 0;
}

sys_(sched_setscheduler, int pid, int policy, const struct sched_param *param)
{
    pcb_t process = pid == 0 ? get_current_task()->parent_group : found_pcb(pid);
    if (process == NULL || process->status == DEATH || process->status == OUT || process->status == ZOMBIE)
        return SYSCALL_FAULT_(ESRCH);
    if (param == NULL) return SYSCALL_FAULT_(EFAULT);

    struct sched_param sched_param = {};
    if (!copy_from_user_pagedir(current_user_pagedir(), &sched_param, param, sizeof(sched_param)))
        return SYSCALL_FAULT_(EFAULT);

    if (policy != SCHED_OTHER || sched_param.sched_priority != 0) return SYSCALL_FAULT_(EINVAL);
    return 0;
}

sys_(sched_setaffinity, int pid, size_t cpusetsize, const void *mask)
{
    static constexpr size_t SCHED_CPUSET_MAX_BYTES = 128;

    size_t cpu_id = TASK_CPU_UNASSIGNED;
    if (!sched_target_home_cpu(pid, &cpu_id)) return SYSCALL_FAULT_(ESRCH);
    if (cpusetsize == 0 || cpusetsize > SCHED_CPUSET_MAX_BYTES) return SYSCALL_FAULT_(EINVAL);
    if (mask == NULL) return SYSCALL_FAULT_(EFAULT);

    uint8_t cpuset[SCHED_CPUSET_MAX_BYTES] = {};
    if (!copy_from_user_pagedir(current_user_pagedir(), cpuset, mask, cpusetsize)) return SYSCALL_FAULT_(EFAULT);
    if (cpu_id < get_cpu_num())
    {
        if (cpu_id / 8 >= cpusetsize || (cpuset[cpu_id / 8] & (uint8_t)(1U << (cpu_id % 8))) == 0)
            return SYSCALL_FAULT_(EINVAL);
    }
    else
    {
        bool any_cpu = false;
        for (size_t cpu = 0; cpu < get_cpu_num() && cpu / 8 < cpusetsize; cpu++)
            any_cpu |= (cpuset[cpu / 8] & (uint8_t)(1U << (cpu % 8))) != 0;
        if (!any_cpu) return SYSCALL_FAULT_(EINVAL);
    }

    return 0;
}

sys_(rt_sigprocmask, int how, sigset_t *set, sigset_t *oldset)
{
    return syscall_ssetmask(how, set, oldset);
}

sys_(rt_sigaction, int sig, sigaction_t *action, sigaction_t *oldaction, size_t sigsetsize)
{
    if (sigsetsize < sizeof(sigset_t)) return SYSCALL_FAULT_(EINVAL);
    int ret = syscall_sig_action(sig, action, oldaction);
    return ret < 0 ? (uint64_t)ret : (uint64_t)ret;
}

sys_(kill, int pid, int sig)
{
    pcb_t target = NULL;
    if (pid > 0) target = found_pcb(pid);
    else if (pid == 0) target = get_current_task()->parent_group;
    else return SYSCALL_FAULT_(ENOSYS);

    if (target == NULL) return SYSCALL_FAULT_(ESRCH);
    int ret = signal_send_process(target, sig);
    return ret < 0 ? (uint64_t)ret : (uint64_t)ret;
}

sys_(tgkill, int tgid, int tid, int sig)
{
    pcb_t target = found_pcb(tgid);
    if (target == NULL) return SYSCALL_FAULT_(ESRCH);
    if (tid <= 0 || found_thread(target, tid) == NULL) return SYSCALL_FAULT_(ESRCH);

    int ret = signal_send_process(target, sig);
    return ret < 0 ? (uint64_t)ret : (uint64_t)ret;
}

extern fd_file_handle *fd_dup(fd_file_handle *src);

sys_(dup2, int fd, int newfd)
{
    if (unlikely(fd < 0 || newfd < 0)) return SYSCALL_FAULT_(EBADF);
    if (fd == newfd) return newfd;

    fd_file_handle *handle =  (fd_file_handle*)queue_get(get_current_task()->parent_group->file_open, fd);
    if (unlikely(handle == NULL)) return SYSCALL_FAULT_(EBADF);
    trace_udev_fd_result("dup2-src", fd, handle, newfd, 0, 0);

    fd_file_handle *old_handle =  (fd_file_handle*)queue_get(get_current_task()->parent_group->file_open, newfd);
    if (old_handle != NULL)
    {
        trace_udev_fd_result("dup2-replace", newfd, old_handle, fd, 0, 0);
        queue_remove_at(get_current_task()->parent_group->file_open, newfd);
        vfs_close(old_handle->node);
        free(old_handle);
    }

    fd_file_handle *new_handle = fd_dup(handle);
    if (new_handle == NULL) return SYSCALL_FAULT_(ENOMEM);
    new_handle->flags &= ~O_CLOEXEC;
    new_handle->fd = newfd;
    if (queue_enqueue_id(get_current_task()->parent_group->file_open, new_handle, newfd) == (size_t)-1)
    {
        vfs_close(new_handle->node);
        free(new_handle);
        return SYSCALL_FAULT_(EBADF);
    }
    trace_udev_fd_result("dup2-done", newfd, new_handle, fd, 0, newfd);
    return newfd;
}

sys_(dup3, int fd, int newfd, int flags)
{
    if (fd == newfd) return SYSCALL_FAULT_(EINVAL);
    if ((flags & ~O_CLOEXEC) != 0) return SYSCALL_FAULT_(EINVAL);

    int ret = (int)sys_dup2(fd, newfd, 0, 0, 0, 0, regs);
    if (ret < 0) return ret;

    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, newfd);
    if (handle != NULL)
    {
        if (flags & O_CLOEXEC) handle->flags |= O_CLOEXEC;
        else handle->flags &= ~O_CLOEXEC;
    }
    return ret;
}

sys_(dup, int fd)
{
    if (unlikely(fd < 0)) return SYSCALL_FAULT_(EINVAL);
    fd_file_handle *handle =  (fd_file_handle*)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL) return SYSCALL_FAULT_(EBADF);
    fd_file_handle *new_handle = fd_dup(handle);
    if (new_handle == NULL) return SYSCALL_FAULT_(ENOMEM);
    new_handle->flags &= ~O_CLOEXEC;
    return new_handle->fd      = queue_enqueue_lowest(get_current_task()->parent_group->file_open, new_handle);
}

static int fd_dup_from(fd_file_handle *handle, int minfd, bool cloexec)
{
    if (handle == NULL || minfd < 0) return -EINVAL;

    fd_file_handle *new_handle = fd_dup(handle);
    if (new_handle == NULL) return -ENOMEM;
    if (cloexec) new_handle->flags |= O_CLOEXEC;
    else new_handle->flags &= ~O_CLOEXEC;

    lock_queue *queue = get_current_task()->parent_group->file_open;
    int newfd = minfd;
    while (queue_get(queue, (size_t)newfd) != NULL) newfd++;

    new_handle->fd = queue_enqueue_id(queue, new_handle, (size_t)newfd);
    if (new_handle->fd == (size_t)-1)
    {
        vfs_close(new_handle->node);
        free(new_handle);
        return -EBADF;
    }
    return newfd;
}

sys_(fcntl, int fd, int cmd, uint64_t arg)
{
    if (fd < 0 || cmd < 0) return SYSCALL_FAULT_(EINVAL);
    fd_file_handle *handle =  (fd_file_handle*)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL) return SYSCALL_FAULT_(EBADF);

    switch (cmd)
    {
    case F_GETFD:
    {
        int ret = (handle->flags & O_CLOEXEC) ? FD_CLOEXEC : 0;
        trace_udev_fd_result("fcntl-getfd", fd, handle, cmd, arg, ret);
        return ret;
    }
    case F_SETFD:
        if (arg & FD_CLOEXEC) handle->flags |= O_CLOEXEC;
        else handle->flags &= ~O_CLOEXEC;
        trace_udev_fd_result("fcntl-setfd", fd, handle, cmd, arg, 0);
        return 0;
    case F_DUPFD_CLOEXEC:
    {
        int ret = fd_dup_from(handle, (int)arg, true);
        trace_udev_fd_result("fcntl-dupfd-cloexec", fd, handle, cmd, arg, ret);
        return ret;
    }
    case F_DUPFD:
    {
        int ret = fd_dup_from(handle, (int)arg, false);
        trace_udev_fd_result("fcntl-dupfd", fd, handle, cmd, arg, ret);
        return ret;
    }
    case F_GETFL:
        if (trace_ptyxis_task() && handle->node != NULL && (handle->node->type & (file_ptmx | file_pts)))
            write_serial_fmt("[DEBUG-ptyxis] fcntl-getfl fd=%d flags=0x%llx node=%p type=0x%x handle=%p ref=%u\n",
                             fd, (unsigned long long)handle->flags, handle->node, handle->node->type,
                             handle->node->handle, handle->node->refcount);
        trace_udev_fd_result("fcntl-getfl", fd, handle, cmd, arg, handle->flags);
        return handle->flags;
    case F_SETFL:
        {uint32_t valid_flags  = O_APPEND | O_DIRECT | O_NOATIME | O_NONBLOCK;
        handle->node->flags  &= ~valid_flags;
        handle->node->flags  |= arg & valid_flags;
        handle->flags        &= ~valid_flags;
        handle->flags        |= arg & valid_flags;
        if (handle->node->type & file_socket) {
            int ret = socket_apply_flags(handle->node, handle->node->flags);
            if (ret < 0) return SYSCALL_FAULT_(-ret);
        }}
        if (trace_ptyxis_task() && handle->node != NULL && (handle->node->type & (file_ptmx | file_pts)))
            write_serial_fmt("[DEBUG-ptyxis] fcntl-setfl fd=%d arg=0x%llx flags=0x%llx node=%p type=0x%x handle=%p ref=%u\n",
                             fd, (unsigned long long)arg, (unsigned long long)handle->flags, handle->node,
                             handle->node->type, handle->node->handle, handle->node->refcount);
        trace_udev_fd_result("fcntl-setfl", fd, handle, cmd, arg, 0);
        return 0;
    case F_GETLK:
    case F_SETLK:
    case F_SETLKW:
        trace_udev_fd_result("fcntl-lock", fd, handle, cmd, arg, 0);
        return 0;
    case F_GET_SEALS:
    {
        anonfs_memfd_t *memfd = sys_fd_memfd(handle);
        if (memfd == NULL)
        {
            trace_udev_fd_result("fcntl-get-seals", fd, handle, cmd, arg, -EINVAL);
            return SYSCALL_FAULT_(EINVAL);
        }
        spin_lock(&memfd->lock);
        int ret = (int)memfd->seals;
        spin_unlock(&memfd->lock);
        if (fd_shm_trace_enabled(handle))
        {
            write_serial_fmt("[shm-trace] fcntl task=%s fd=%d cmd=F_GET_SEALS ret=%d\n",
                             trace_task_name(),
                             fd,
                             ret);
        }
        trace_udev_fd_result("fcntl-get-seals", fd, handle, cmd, arg, ret);
        return ret;
    }
    case F_ADD_SEALS:
    {
        uint32_t seals = (uint32_t)arg;
        uint32_t valid_seals = F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE |
                               F_SEAL_FUTURE_WRITE | F_SEAL_EXEC;
        anonfs_memfd_t *memfd = sys_fd_memfd(handle);
        if (memfd == NULL || (seals & ~valid_seals) != 0)
        {
            trace_udev_fd_result("fcntl-add-seals", fd, handle, cmd, arg, -EINVAL);
            return SYSCALL_FAULT_(EINVAL);
        }

        spin_lock(&memfd->lock);
        bool allowed = (memfd->flags & MFD_ALLOW_SEALING) != 0 && (memfd->seals & F_SEAL_SEAL) == 0;
        if (allowed) memfd->seals |= seals;
        spin_unlock(&memfd->lock);

        if (!allowed)
        {
            if (fd_shm_trace_enabled(handle))
            {
                write_serial_fmt("[shm-trace] fcntl task=%s fd=%d cmd=F_ADD_SEALS seals=0x%x ret=-EPERM flags=0x%x current=0x%x\n",
                                 trace_task_name(),
                                 fd,
                                 seals,
                                 memfd->flags,
                                 memfd->seals);
            }
            trace_udev_fd_result("fcntl-add-seals", fd, handle, cmd, arg, -EPERM);
            return SYSCALL_FAULT_(EPERM);
        }
        if (fd_shm_trace_enabled(handle))
        {
            write_serial_fmt("[shm-trace] fcntl task=%s fd=%d cmd=F_ADD_SEALS seals=0x%x ret=0\n",
                             trace_task_name(),
                             fd,
                             seals);
        }
        trace_udev_fd_result("fcntl-add-seals", fd, handle, cmd, arg, 0);
        return 0;
    }
    default: break;
    }
    trace_udev_fd_result("fcntl-unknown", fd, handle, cmd, arg, 0);
    return 0;
}

sys_(fork)
{
    return process_fork(regs, false, 0);
}

sys_(clone, uint64_t flags, uint64_t stack, int *parent_tid, int *child_tid, uint64_t tls)
{
    return thread_clone(regs, flags, stack, parent_tid, child_tid, tls);
}

sys_(clone3, struct clone_args *cl_args, size_t size)
{
    if (size < 64) return SYSCALL_FAULT_(EINVAL);
    if (size > sizeof(struct clone_args)) size = sizeof(struct clone_args);

    struct clone_args args;
    page_directory_t *pagedir = current_user_pagedir();
    if (pagedir == NULL) return SYSCALL_FAULT_(EFAULT);
    memset(&args, 0, sizeof(args));
    if (!copy_from_user_pagedir(pagedir, &args, cl_args, size)) return SYSCALL_FAULT_(EFAULT);

    if ((args.flags & CLONE_PIDFD_FLAG) != 0) return SYSCALL_FAULT_(EINVAL);
    if ((args.flags & 0xffULL) != 0) return SYSCALL_FAULT_(EINVAL);
    if ((args.exit_signal & ~0xffULL) != 0) return SYSCALL_FAULT_(EINVAL);

    uint64_t flags = args.flags;
    if (args.exit_signal != 0 && (flags & 0xFF) == 0)
        flags |= (args.exit_signal & 0xFF);

    uint64_t stack      = args.stack;
    if ((flags & CLONE_THREAD_FLAG) != 0)
    {
        if (args.stack_size == 0) return SYSCALL_FAULT_(EINVAL);
        if (args.stack > UINT64_MAX - args.stack_size) return SYSCALL_FAULT_(EINVAL);
        stack = args.stack + args.stack_size;
    }
    int     *parent_tid = (args.parent_tid != 0) ? (int *)(uintptr_t)args.parent_tid : NULL;
    int     *child_tid  = (args.child_tid != 0)  ? (int *)(uintptr_t)args.child_tid  : NULL;
    uint64_t tls        = args.tls;

    uint64_t result = thread_clone(regs, flags, stack, parent_tid, child_tid, tls);
    return result;
}

sys_(get_tid)
{
    return get_current_task()->tid;
}

sys_(set_tid_address, int *tidptr)
{
    tcb_t task = get_current_task();
    if (task == NULL) return SYSCALL_FAULT_(ESRCH);

    task->clear_child_tid = (uint64_t)tidptr;
    task->tid_directory   = task->parent_group != NULL ? task->parent_group->pagedir : NULL;
    return task->tid;
}

sys_(set_robust_list, void *head, size_t len)
{
    tcb_t task = get_current_task();
    if (task == NULL) return SYSCALL_FAULT_(EINVAL);

    if (len != 24) return SYSCALL_FAULT_(EINVAL);
    if (head != NULL && !user_word_accessible(current_user_pagedir(), head)) return SYSCALL_FAULT_(EFAULT);

    task->robust_list_head = head;
    task->robust_list_len  = len;
    return 0;
}

sys_(rseq, void *rseq, uint32_t rseq_len, int flags, uint32_t sig)
{
    (void)rseq;
    (void)rseq_len;
    (void)flags;
    (void)sig;
    return SYSCALL_FAULT_(ENOSYS);
}

sys_(futex, uint32_t *uaddr, int op, uint32_t val, const struct timespec *timeout, uint32_t *uaddr2, uint32_t val3)
{
    (void)uaddr2;

    page_directory_t *pagedir = current_user_pagedir();
    if (pagedir == NULL || uaddr == NULL) return SYSCALL_FAULT_(EFAULT);

    int cmd = op & FUTEX_CMD_MASK;
    uint32_t bitset = cmd == FUTEX_WAIT_BITSET ? val3 : 0xffffffffU;

    switch (cmd)
    {
    case FUTEX_WAIT:
    case FUTEX_WAIT_BITSET: {
        if (bitset == 0) return SYSCALL_FAULT_(EINVAL);

        uint32_t current = 0;
        int read_ret = futex_read_user_word(pagedir, uaddr, &current);
        if (read_ret < 0) return SYSCALL_FAULT_(-read_ret);
        if (current != val)
        {
            if (trace_xfce_task())
                write_serial_fmt("[xfce-trace] sys:futex-wait task=%s op=0x%x uaddr=%p val=%u cur=%u ret=-EAGAIN\n",
                                 trace_task_name(),
                                 op,
                                 uaddr,
                                 val,
                                 current);
            return SYSCALL_FAULT_(EAGAIN);
        }

        tcb_t task = get_current_task();
        if (task == NULL) return SYSCALL_FAULT_(ESRCH);

        uint64_t wakeup_time = 0;
        if (timeout != NULL)
        {
            struct timespec ktmo;
            uint64_t timeout_ns = 0;
            if (!copy_from_user_pagedir(pagedir, &ktmo, timeout, sizeof(ktmo)))
                return SYSCALL_FAULT_(EFAULT);
            if (!checked_timespec_to_ns(&ktmo, &timeout_ns)) return SYSCALL_FAULT_(EINVAL);

            if (cmd == FUTEX_WAIT_BITSET)
            {
                uint64_t now_ns = (op & FUTEX_CLOCK_REALTIME) ? realtime_ns() : bootNanoTime();
                if (timeout_ns <= now_ns) return SYSCALL_FAULT_(ETIMEDOUT);
                timeout_ns -= now_ns;
            }

            uint64_t now_ns = nanoTime();
            wakeup_time = timeout_ns > UINT64_MAX - now_ns ? UINT64_MAX : now_ns + timeout_ns;
        }

        futex_waiter waiter = {};
        waiter.uaddr = uaddr;
        waiter.pagedir = pagedir;
        waiter.bitset = bitset;
        waiter.task = task;

        int prepare_ret = futex_prepare_waiter(&waiter, val, wakeup_time);
        if (prepare_ret < 0) return SYSCALL_FAULT_(-prepare_ret);
        uint64_t futex_start = nanoTime();

        if (trace_xfce_task())
            write_serial_fmt("[xfce-trace] sys:futex-wait-enter task=%s op=0x%x uaddr=%p val=%u timeout=%s bitset=0x%x\n",
                             trace_task_name(),
                             op,
                             uaddr,
                             val,
                             timeout != NULL ? "yes" : "no",
                             bitset);

        while (task->status == FUTEX)
            scheduler_yield();

        bool still_queued = futex_dequeue_waiter(&waiter);
        if (task->status == START) task->status = RUNNING;
        if (still_queued && wakeup_time != 0 && nanoTime() >= wakeup_time)
        {
            if (trace_xfce_task())
                write_serial_fmt("[xfce-trace] sys:futex-wait-exit task=%s uaddr=%p ret=-ETIMEDOUT elapsed=%llu\n",
                                 trace_task_name(),
                                 uaddr,
                                 (unsigned long long)(nanoTime() - futex_start));
            return SYSCALL_FAULT_(ETIMEDOUT);
        }
        if (trace_xfce_task())
            write_serial_fmt("[xfce-trace] sys:futex-wait-exit task=%s uaddr=%p ret=0 elapsed=%llu\n",
                             trace_task_name(),
                             uaddr,
                             (unsigned long long)(nanoTime() - futex_start));
        return 0;
    }
    case FUTEX_WAKE:
    case FUTEX_WAKE_BITSET:
    {
        uint32_t wake_bitset = cmd == FUTEX_WAKE_BITSET ? val3 : 0xffffffffU;
        if (wake_bitset == 0) return SYSCALL_FAULT_(EINVAL);
        int woken = futex_wake_waiters(uaddr, pagedir, (int)val, wake_bitset);
        if (trace_xfce_task())
            write_serial_fmt("[xfce-trace] sys:futex-wake task=%s uaddr=%p n=%u ret=%d\n",
                             trace_task_name(),
                             uaddr,
                             val,
                             woken);
        return woken;
    }
    default:
        return SYSCALL_FAULT_(ENOSYS);
    }
}

sys_(vfork)
{
    return process_fork(regs, true, 0);
}

sys_(execve, char *path, char **argv, char **envp)
{
    if (unlikely(path == NULL)) return SYSCALL_FAULT_(EINVAL);
    return process_execve(path, argv, envp);
}

sys_(fstat, int fd, struct stat *buf)
{
    if (unlikely(buf == NULL)) return SYSCALL_FAULT_(EINVAL);

    fd_file_handle *handle =  (fd_file_handle*)queue_get(get_current_task()->parent_group->file_open, fd);
    if (unlikely(handle == NULL)) return SYSCALL_FAULT_(EBADF);
    struct stat kstat;
    uint64_t ret = fill_stat_from_node(handle->node, &kstat);
    if (trace_udev_task())
    {
        write_serial_fmt("[udev-trace] sys:fstat task=%s fd=%d ret=%lld node=%p type=0x%x mode=0%llo rdev=%llu size=%llu\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         fd,
                         (long long)ret,
                         handle->node,
                         handle->node != NULL ? handle->node->type : 0,
                         (unsigned long long)kstat.st_mode,
                         (unsigned long long)kstat.st_rdev,
                         (unsigned long long)kstat.st_size);
    }
    if ((int64_t)ret < 0) return ret;
    return copy_stat_to_user(buf, &kstat);
}

sys_(time, int64_t *timer)
{
    int64_t timestamp = (int64_t)(realtime_ns() / 1000000000ULL);
    if (timer != NULL && !copy_to_user_pagedir(current_user_pagedir(), timer, &timestamp, sizeof(timestamp)))
        return SYSCALL_FAULT_(EFAULT);
    return (uint64_t)timestamp;
}

sys_(gettimeofday, struct timeval *tv, void *tz)
{
    (void)tz;
    if (tv == NULL) return SYSCALL_FAULT_(EINVAL);

    struct timeval ktv;
    uint64_t now_ns = realtime_ns();
    ktv.tv_sec = (long)(now_ns / 1000000000ULL);
    ktv.tv_usec = (long)((now_ns % 1000000000ULL) / 1000ULL);
    if (!copy_to_user_pagedir(current_user_pagedir(), tv, &ktv, sizeof(ktv))) return SYSCALL_FAULT_(EFAULT);
    return 0;
}

sys_(getrusage, int who, struct rusage *usage)
{
    if (usage == NULL) return SYSCALL_FAULT_(EFAULT);
    if (who != 0 && who != -1 && who != 1) return SYSCALL_FAULT_(EINVAL);

    struct rusage kusage;
    memset(&kusage, 0, sizeof(kusage));
    return copy_to_user_pagedir(current_user_pagedir(), usage, &kusage, sizeof(kusage)) ? 0 : SYSCALL_FAULT_(EFAULT);
}

sys_(clock_gettime, uint64_t arg0, struct timespec *ts)
{
    struct timespec kts;
    memset(&kts, 0, sizeof(kts));

    switch (arg0)
    {
    case 1:
    case 6:
    case 4: {
        uint64_t nano = bootNanoTime();
        kts.tv_sec    = nano / 1000000000ULL;
        kts.tv_nsec   = nano % 1000000000ULL;
        if (ts != NULL && !copy_to_user_pagedir(current_user_pagedir(), ts, &kts, sizeof(kts)))
            return SYSCALL_FAULT_(EFAULT);
        return 0;
    }
    case 0:
    case 5: {
        uint64_t now_ns = realtime_ns();
        kts.tv_sec  = now_ns / 1000000000ULL;
        kts.tv_nsec = now_ns % 1000000000ULL;
        if (ts != NULL && !copy_to_user_pagedir(current_user_pagedir(), ts, &kts, sizeof(kts)))
            return SYSCALL_FAULT_(EFAULT);
        return 0;
    }
    case 7: {
        uint64_t nano = bootNanoTime();
        kts.tv_sec    = nano / 1000000000ULL;
        kts.tv_nsec   = nano % 1000000000ULL;
        if (ts != NULL && !copy_to_user_pagedir(current_user_pagedir(), ts, &kts, sizeof(kts)))
            return SYSCALL_FAULT_(EFAULT);
        return 0;
    }
    default: write_serial_fmt("clock not supported(%d)\n", arg0); return SYSCALL_FAULT_(EINVAL);
    }
}

sys_(clock_getres)
{
    struct timespec *ts = (struct timespec *)arg1;
    if (ts == NULL) return SYSCALL_FAULT_(EINVAL);
    struct timespec kts;
    memset(&kts, 0, sizeof(kts));
    kts.tv_nsec = 1000000;
    if (!copy_to_user_pagedir(current_user_pagedir(), ts, &kts, sizeof(kts))) return SYSCALL_FAULT_(EFAULT);
    return 0;
}

sys_(shutdown, int fd, int how)
{
    int ret = socket_shutdown(fd, how);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    trace_udev_fd_result("shutdown", fd, handle, (uint64_t)how, 0, ret);
    if (ret < 0) return SYSCALL_FAULT_(-ret);
    return ret;
}


sys_(mkdir, char *name, uint64_t mode)
{
    if (name == NULL) return SYSCALL_FAULT_(EINVAL);
    char *user_path = NULL;
    int copy_ret = copy_string_from_user(&user_path, name, USER_PATH_MAX);
    if (copy_ret < 0) return SYSCALL_FAULT_((int)-copy_ret);

    char  *npath = vfs_cwd_path_build(user_path);
    free(user_path);
    if (npath == NULL) return SYSCALL_FAULT_(ENOMEM);
    size_t ret   = vfs_mkdir(npath) == VFS_STATUS_FAILED ? SYSCALL_FAULT_(EIO) : 0;
    if (trace_udev_path(npath))
        write_serial_fmt("[udev-trace] sys:mkdir task=%s path=%s mode=0%llo ret=%lld\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         npath,
                         (unsigned long long)mode,
                         (long long)ret);
    if (ret == 0)
    {
        vfs_node_t node = vfs_open(npath);
        if (node != NULL)
        {
            stamp_node_owner(node);
            if ((mode & 07777) != 0) node->mode = (uint16_t)(mode & 07777);
            vfs_close(node);
        }
    }
    free(npath);
    return ret;
}

sys_(bind, int fd, const struct sockaddr *addr, socklen_t addrlen)
{
    if (addr == NULL) return SYSCALL_FAULT_(EINVAL);
    if (addrlen < SOCKET_ADDR_MIN || addrlen > SOCKET_ADDR_MAX) return SYSCALL_FAULT_(EINVAL);
    socket_addr_storage kaddr;
    memset(&kaddr, 0, sizeof(kaddr));
    if (!copy_from_user_pagedir(current_user_pagedir(), &kaddr, addr, addrlen)) return SYSCALL_FAULT_(EFAULT);
    trace_udev_sockaddr("bind", (const struct sockaddr *)&kaddr, addrlen);
    int ret = socket_bind(fd, (const struct sockaddr *)&kaddr, addrlen);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    trace_udev_fd_result("bind", fd, handle, addrlen, 0, ret);
    if (ret < 0) return SYSCALL_FAULT_(-ret);
    return ret;
}

sys_(listen, int fd, int backlog)
{
    int ret = socket_listen(fd, backlog);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    trace_udev_fd_result("listen", fd, handle, (uint64_t)backlog, 0, ret);
    if (ret < 0) return SYSCALL_FAULT_(-ret);
    return ret;
}

sys_(lseek, int fd, int64_t offset, size_t whence)
{
    fd_file_handle *handle =  (fd_file_handle*)queue_get(get_current_task()->parent_group->file_open, fd);
    if (unlikely(handle == NULL)) return SYSCALL_FAULT_(EBADF);
    if (handle->node->type & (file_socket | file_pipe)) return SYSCALL_FAULT_(ESPIPE);

    uint64_t new_offset = 0;
    switch (whence)
    {
    case SEEK_SET:
        if (offset < 0) return SYSCALL_FAULT_(EINVAL);
        new_offset = (uint64_t)offset;
        break;
    case SEEK_CUR:
        if (!add_u64_i64(handle->offset, offset, &new_offset)) return SYSCALL_FAULT_(EINVAL);
        break;
    case SEEK_END:
        if (!add_u64_i64(handle->node->size, offset, &new_offset)) return SYSCALL_FAULT_(EINVAL);
        break;
    case SEEK_DATA:
        if (offset < 0) return SYSCALL_FAULT_(EINVAL);
        if (offset >= handle->node->size) return SYSCALL_FAULT_(ENXIO);
        new_offset = (uint64_t)offset;
        break;
    case SEEK_HOLE:
        if (offset < 0) return SYSCALL_FAULT_(EINVAL);
        if (offset >= handle->node->size) return SYSCALL_FAULT_(ENXIO);
        return handle->node->size;
    default: return SYSCALL_FAULT_(EINVAL);
    }

    handle->offset = (size_t)new_offset;
    return handle->offset;
}

sys_(umask, uint64_t mask)
{
    pcb_t process = get_current_task()->parent_group;
    if (process == NULL) return 0;

    uint16_t old_mask = process->umask & 0777;
    process->umask = (uint16_t)(mask & 0777);
    return old_mask;
}

static uint64_t select_common(int nfds, uint8_t *read, uint8_t *write, uint8_t *except,
                              const struct timeval *ktimeout)
{
    if (nfds < 0) return SYSCALL_FAULT_(EINVAL);
    size_t bitmap_bytes = 0;
    if (!user_bitmap_bytes((uint64_t)nfds, &bitmap_bytes)) return SYSCALL_FAULT_(EINVAL);

    page_directory_t *pagedir = current_user_pagedir();
    uint8_t *kread = NULL;
    uint8_t *kwrite = NULL;
    uint8_t *kexcept = NULL;
    if (bitmap_bytes > 0)
    {
        if (read)
        {
            kread = (uint8_t *)malloc(bitmap_bytes);
            if (kread == NULL) return SYSCALL_FAULT_(ENOMEM);
            if (!copy_from_user_pagedir(pagedir, kread, read, bitmap_bytes)) { free(kread); return SYSCALL_FAULT_(EFAULT); }
        }
        if (write)
        {
            kwrite = (uint8_t *)malloc(bitmap_bytes);
            if (kwrite == NULL) { free(kread); return SYSCALL_FAULT_(ENOMEM); }
            if (!copy_from_user_pagedir(pagedir, kwrite, write, bitmap_bytes)) { free(kread); free(kwrite); return SYSCALL_FAULT_(EFAULT); }
        }
        if (except)
        {
            kexcept = (uint8_t *)malloc(bitmap_bytes);
            if (kexcept == NULL) { free(kread); free(kwrite); return SYSCALL_FAULT_(ENOMEM); }
            if (!copy_from_user_pagedir(pagedir, kexcept, except, bitmap_bytes)) { free(kread); free(kwrite); free(kexcept); return SYSCALL_FAULT_(EFAULT); }
        }
    }

    size_t         complength = sizeof(struct pollfd);
    struct pollfd *comp       = (struct pollfd *)malloc(complength);
    if (comp == NULL) { free(kread); free(kwrite); free(kexcept); return SYSCALL_FAULT_(ENOMEM); }
    memset(comp, 0, complength);
    size_t compIndex = 0;
    if (kread)
    {
        for (int i = 0; i < nfds; i++)
        {
            if (select_bitmap(kread, i)) select_add(&comp, &compIndex, &complength, i, POLLIN);
        }
    }
    if (kwrite)
    {
        for (int i = 0; i < nfds; i++)
        {
            if (select_bitmap(kwrite, i)) select_add(&comp, &compIndex, &complength, i, POLLOUT);
        }
    }
    if (kexcept)
    {
        for (int i = 0; i < nfds; i++)
        {
            if (select_bitmap(kexcept, i)) select_add(&comp, &compIndex, &complength, i, POLLPRI | POLLERR);
        }
    }

    if (kread) memset(kread, 0, bitmap_bytes);
    if (kwrite) memset(kwrite, 0, bitmap_bytes);
    if (kexcept) memset(kexcept, 0, bitmap_bytes);

    int64_t time = 0;
    if (ktimeout == NULL) { time = -1; }
    else if (ktimeout->tv_sec == -1 || ktimeout->tv_usec == -1) { time = -1; }
    else
    {
        if (ktimeout->tv_sec < 0 || ktimeout->tv_usec < 0 || ktimeout->tv_usec >= 1000000)
        {
            free(kread); free(kwrite); free(kexcept); free(comp);
            return SYSCALL_FAULT_(EINVAL);
        }
        size_t sec_ms = 0;
        size_t usec_with_rounding = 0;
        size_t usec_ms = 0;
        if (!checked_mul_size((size_t)ktimeout->tv_sec, 1000, &sec_ms) ||
            !checked_add_size((size_t)ktimeout->tv_usec, 999, &usec_with_rounding) ||
            !checked_add_size(sec_ms, usec_with_rounding / 1000, &usec_ms))
        {
            free(kread); free(kwrite); free(kexcept); free(comp);
            return SYSCALL_FAULT_(EINVAL);
        }
        if (usec_ms > INT64_MAX)
        {
            free(kread); free(kwrite); free(kexcept); free(comp);
            return SYSCALL_FAULT_(EINVAL);
        }
        time = (int64_t)usec_ms;
    }

    uint64_t timeout_ns = 0;
    bool infinite_timeout = false;
    if (!poll_timeout_ms_to_ns(time, &timeout_ns, &infinite_timeout))
    {
        free(kread); free(kwrite); free(kexcept); free(comp);
        return SYSCALL_FAULT_(EINVAL);
    }

    size_t res = poll_kernel_fds(comp, compIndex, timeout_ns, infinite_timeout);

    if ((int64_t)res < 0)
    {
        free(kread); free(kwrite); free(kexcept); free(comp);
        return res;
    }

    size_t verify = 0;
    for (size_t i = 0; i < compIndex; i++)
    {
        if (!comp[i].revents) continue;
        if (comp[i].events & POLLIN && comp[i].revents & POLLIN)
        {
            if (kread) select_bitmap_set(kread, comp[i].fd);
            verify++;
        }
        if (comp[i].events & POLLOUT && comp[i].revents & POLLOUT)
        {
            if (kwrite) select_bitmap_set(kwrite, comp[i].fd);
            verify++;
        }
        if ((comp[i].events & POLLPRI && comp[i].revents & POLLPRI))
        {
            if (kexcept) select_bitmap_set(kexcept, comp[i].fd);
            verify++;
        }
    }

    if (kread && !copy_to_user_pagedir(pagedir, read, kread, bitmap_bytes))
    {
        free(kread); free(kwrite); free(kexcept); free(comp);
        return SYSCALL_FAULT_(EFAULT);
    }
    if (kwrite && !copy_to_user_pagedir(pagedir, write, kwrite, bitmap_bytes))
    {
        free(kread); free(kwrite); free(kexcept); free(comp);
        return SYSCALL_FAULT_(EFAULT);
    }
    if (kexcept && !copy_to_user_pagedir(pagedir, except, kexcept, bitmap_bytes))
    {
        free(kread); free(kwrite); free(kexcept); free(comp);
        return SYSCALL_FAULT_(EFAULT);
    }

    free(kread);
    free(kwrite);
    free(kexcept);
    free(comp);
    return verify;
}

sys_(select, int nfds, uint8_t *read, uint8_t *write, uint8_t *except, struct timeval *timeout)
{
    struct timeval ktimeout;
    const struct timeval *ktimeout_ptr = NULL;
    if (timeout != NULL)
    {
        if (!copy_from_user_pagedir(current_user_pagedir(), &ktimeout, timeout, sizeof(ktimeout)))
            return SYSCALL_FAULT_(EFAULT);
        ktimeout_ptr = &ktimeout;
    }

    return select_common(nfds, read, write, except, ktimeout_ptr);
}

sys_(pselect6, uint64_t nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, struct timespec *timeout,
     WeirdPselect6 *weirdPselect6)
{
    size_t bitmap_bytes = 0;
    if (!user_bitmap_bytes(nfds, &bitmap_bytes)) return SYSCALL_FAULT_(EINVAL);
    page_directory_t *pagedir = current_user_pagedir();
    if (readfds && !user_range_mapped(pagedir, readfds, bitmap_bytes)) { return SYSCALL_FAULT_(EFAULT); }
    if (writefds && !user_range_mapped(pagedir, writefds, bitmap_bytes)) { return SYSCALL_FAULT_(EFAULT); }
    if (exceptfds && !user_range_mapped(pagedir, exceptfds, bitmap_bytes)) { return SYSCALL_FAULT_(EFAULT); }

    WeirdPselect6 kweird;
    memset(&kweird, 0, sizeof(kweird));
    if (weirdPselect6 != NULL &&
        !copy_from_user_pagedir(pagedir, &kweird, weirdPselect6, sizeof(kweird)))
    {
        return SYSCALL_FAULT_(EFAULT);
    }
    size_t    sigsetsize = kweird.ss_len;
    sigset_t *sigmask    = kweird.ss;
    if (sigmask != NULL && sigsetsize < sizeof(sigset_t)) { return SYSCALL_FAULT_(EINVAL); }
    sigset_t origmask = 0;
    if (sigmask)
    {
        sigset_t requested_mask = 0;
        if (!copy_from_user_pagedir(pagedir, &requested_mask, sigmask, sizeof(requested_mask)))
        {
            return SYSCALL_FAULT_(EFAULT);
        }
        signal_setmask(SIG_SETMASK, &requested_mask, &origmask);
    }
    struct timeval timeoutConv;
    const struct timeval *timeoutPtr = NULL;
    if (timeout)
    {
        struct timespec ktimeout;
        if (!copy_from_user_pagedir(pagedir, &ktimeout, timeout, sizeof(ktimeout)))
        {
            if (sigmask) { signal_setmask(SIG_SETMASK, &origmask, NULL); }
            return SYSCALL_FAULT_(EFAULT);
        }
        if (ktimeout.tv_sec < 0 || ktimeout.tv_nsec < 0 || ktimeout.tv_nsec >= 1000000000L)
        {
            if (sigmask) { signal_setmask(SIG_SETMASK, &origmask, NULL); }
            return SYSCALL_FAULT_(EINVAL);
        }
        timeoutConv =
            (struct timeval){.tv_sec = (long)ktimeout.tv_sec, .tv_usec = (long)(ktimeout.tv_nsec / 1000)};
        timeoutPtr = &timeoutConv;
    }

    size_t ret = select_common((int)nfds, (uint8_t *)readfds, (uint8_t *)writefds, (uint8_t *)exceptfds,
                               timeoutPtr);
    if (sigmask) { signal_setmask(SIG_SETMASK, &origmask, NULL); }
    return ret;
}


sys_(getdents, int fd, struct dirent *dents, size_t size)
{
    if (size == 0) return 0;
    if (dents == NULL) return SYSCALL_FAULT_(EINVAL);
    page_directory_t *pagedir = current_user_pagedir();
    if (!user_range_mapped(pagedir, dents, size)) return SYSCALL_FAULT_(EFAULT);

    fd_file_handle *handle =  (fd_file_handle*)queue_get(get_current_task()->parent_group->file_open, fd);
    if (unlikely(handle == NULL)) { return SYSCALL_FAULT_(EBADF); }
    if (handle->node->type != file_dir) { return SYSCALL_FAULT_(ENOTDIR); }
    size_t   child_count   = (uint64_t)list_length(handle->node->child);
    if (trace_udev_task())
    {
        write_serial_fmt("[udev-trace] sys:getdents task=%s fd=%d node=%p name=%s child=%llu offset=%llu size=%llu\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         fd,
                         handle->node,
                         handle->node != NULL && handle->node->name != NULL ? handle->node->name : "(null)",
                         (unsigned long long)child_count,
                         (unsigned long long)handle->offset,
                         (unsigned long long)size);
    }
    size_t   max_dents_num = size / sizeof(struct dirent);
    size_t   read_count    = 0;
    uint64_t offset        = 0;
    vfs_node_t child_node;
    vfs_child_lock();
    list_foreach(handle->node->child, i)
    {
        if (offset < handle->offset) { goto next; }
        if (handle->offset >= (child_count * sizeof(struct dirent))) { break; }
        if (read_count >= max_dents_num) { break; }
        child_node = (vfs_node_t)i->data;
        if (trace_udev_task())
        {
            write_serial_fmt("[udev-trace] sys:getdents entry fd=%d name=%s type=0x%x fsid=%u rdev=%llu handle=%p\n",
                             fd,
                             child_node != NULL && child_node->name != NULL ? child_node->name : "(null)",
                             child_node != NULL ? child_node->type : 0,
                             child_node != NULL ? child_node->fsid : 0,
                             child_node != NULL ? (unsigned long long)child_node->rdev : 0,
                             child_node != NULL ? child_node->handle : NULL);
        }
        struct dirent kd;
        memset(&kd, 0, sizeof(kd));
        kd.d_ino    = (long)child_node->inode;
        kd.d_off    = (long)handle->offset;
        kd.d_reclen = sizeof(struct dirent);
        kd.d_type = dirent_type_from_node(child_node);
        strncpy(kd.d_name, child_node->name, sizeof(kd.d_name) - 1);
        if (!copy_to_user_pagedir(pagedir, &dents[read_count], &kd, sizeof(kd)))
        {
            vfs_child_unlock();
            return read_count > 0 ? read_count * sizeof(struct dirent) : SYSCALL_FAULT_(EFAULT);
        }
        handle->offset += sizeof(struct dirent);
        read_count++;
    next:
        offset += sizeof(struct dirent);
    }
    vfs_child_unlock();
    if (trace_udev_task()) write_serial_fmt("[udev-trace] sys:getdents ret=%llu fd=%d\n",
                                            (unsigned long long)(read_count * sizeof(struct dirent)),
                                            fd);
    trace_udev_fd_result("getdents", fd, handle, size, 0, (int64_t)(read_count * sizeof(struct dirent)));
    return read_count * sizeof(struct dirent);
}

struct linux_dirent64 {
    uint64_t       d_ino;
    int64_t        d_off;
    unsigned short d_reclen;
    unsigned char  d_type;
    char           d_name[1];
} __attribute__((packed));

sys_(getdents64, int fd, void *dents, size_t size)
{
    if (size == 0) return 0;
    if (dents == NULL) return SYSCALL_FAULT_(EINVAL);
    page_directory_t *pagedir = current_user_pagedir();
    if (!user_range_mapped(pagedir, dents, size)) return SYSCALL_FAULT_(EFAULT);

    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (unlikely(handle == NULL)) { return SYSCALL_FAULT_(EBADF); }
    if (handle->node->type != file_dir) { return SYSCALL_FAULT_(ENOTDIR); }

    if (trace_udev_task())
    {
        write_serial_fmt("[udev-trace] sys:getdents64 task=%s fd=%d node=%p name=%s child=%llu offset=%llu size=%llu\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         fd,
                         handle->node,
                         handle->node != NULL && handle->node->name != NULL ? handle->node->name : "(null)",
                         (unsigned long long)list_length(handle->node->child),
                         (unsigned long long)handle->offset,
                         (unsigned long long)size);
    }

    size_t written = 0;
    size_t offset = 0;
    vfs_child_lock();
    list_foreach(handle->node->child, i)
    {
        vfs_node_t child_node = (vfs_node_t)i->data;
        if (trace_udev_task())
        {
            write_serial_fmt("[udev-trace] sys:getdents64 entry fd=%d name=%s type=0x%x fsid=%u rdev=%llu handle=%p\n",
                             fd,
                             child_node != NULL && child_node->name != NULL ? child_node->name : "(null)",
                             child_node != NULL ? child_node->type : 0,
                             child_node != NULL ? child_node->fsid : 0,
                             child_node != NULL ? (unsigned long long)child_node->rdev : 0,
                             child_node != NULL ? child_node->handle : NULL);
        }
        size_t name_len = strlen(child_node->name);
        if (name_len > 255) name_len = 255;
        size_t reclen = offsetof(struct linux_dirent64, d_name) + name_len + 1;
        uint64_t aligned_reclen = 0;
        if (!align_up_u64(reclen, 8, &aligned_reclen) || aligned_reclen > sizeof(struct dirent))
        {
            vfs_child_unlock();
            return written > 0 ? written : SYSCALL_FAULT_(EINVAL);
        }
        reclen = (size_t)aligned_reclen;

        if (offset < handle->offset)
        {
            offset += reclen;
            continue;
        }
        if (written + reclen > size)
        {
            vfs_child_unlock();
            return written > 0 ? written : SYSCALL_FAULT_(EINVAL);
        }

        char record[sizeof(struct dirent)];
        memset(record, 0, sizeof(record));
        struct linux_dirent64 *kd = (struct linux_dirent64 *)record;
        kd->d_ino = (uint64_t)child_node->inode;
        kd->d_off = (int64_t)(offset + reclen);
        kd->d_reclen = (unsigned short)reclen;
        kd->d_type = dirent_type_from_node(child_node);
        strncpy(kd->d_name, child_node->name, name_len);

        if (!copy_to_user_pagedir(pagedir, (uint8_t *)dents + written, record, reclen))
        {
            vfs_child_unlock();
            return written > 0 ? written : SYSCALL_FAULT_(EFAULT);
        }
        written += reclen;
        offset += reclen;
        handle->offset = offset;
    }
    vfs_child_unlock();
    if (trace_udev_task()) write_serial_fmt("[udev-trace] sys:getdents64 ret=%llu fd=%d\n",
                                            (unsigned long long)written,
                                            fd);
    trace_udev_fd_result("getdents64", fd, handle, size, 0, (int64_t)written);
    return written;
}

sys_(newfstatat, int dirfd, char *pathname, struct stat *buf, uint64_t flags)
{
    if (buf == NULL) return SYSCALL_FAULT_(EINVAL);
    uint64_t start_ns = bootNanoTime();
    char *resolved = NULL;
    int path_ret = resolve_user_path_at(dirfd, pathname, &resolved);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);

    struct stat kstat;
    uint64_t ret = (flags & AT_SYMLINK_NOFOLLOW) ?
                   lstat_kernel_path(resolved, &kstat) :
                   stat_kernel_path(resolved, &kstat);
    trace_slow_path_syscall("newfstatat", dirfd, resolved, flags, (int64_t)ret, bootNanoTime() - start_ns);
    if (trace_udev_path(resolved))
    {
        write_serial_fmt("[udev-trace] sys:newfstatat task=%s dirfd=%d path=%s flags=0x%llx ret=%lld mode=0%llo rdev=%llu size=%llu\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         dirfd,
                         resolved,
                         (unsigned long long)flags,
                         (long long)ret,
                         (unsigned long long)kstat.st_mode,
                         (unsigned long long)kstat.st_rdev,
                         (unsigned long long)kstat.st_size);
    }

    free(resolved);
    if ((int64_t)ret < 0) return ret;
    return copy_stat_to_user(buf, &kstat);
}

sys_(statx, int dirfd, char *pathname, uint64_t flags, uint64_t mask, struct statx *buff)
{
    if (pathname == NULL || buff == NULL) return SYSCALL_FAULT_(EINVAL);

    struct stat simple;
    char *resolved = NULL;
    int path_ret = resolve_user_path_at(dirfd, pathname, &resolved);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);

    uint64_t ret = stat_kernel_path(resolved, &simple);
    if (trace_udev_path(resolved))
    {
        write_serial_fmt("[udev-trace] sys:statx task=%s dirfd=%d path=%s flags=0x%llx mask=0x%llx ret=%lld mode=0%llo rdev=%llu size=%llu\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         dirfd,
                         resolved,
                         (unsigned long long)flags,
                         (unsigned long long)mask,
                         (long long)ret,
                         (unsigned long long)simple.st_mode,
                         (unsigned long long)simple.st_rdev,
                         (unsigned long long)simple.st_size);
    }
    free(resolved);
    if ((int64_t)ret < 0) return ret;

    struct statx kstatx;
    memset(&kstatx, 0, sizeof(kstatx));
    kstatx.stx_mask            = mask;
    kstatx.stx_blksize         = simple.st_blksize;
    kstatx.stx_attributes      = 0;
    kstatx.stx_nlink           = simple.st_nlink;
    kstatx.stx_uid             = simple.st_uid;
    kstatx.stx_gid             = simple.st_gid;
    kstatx.stx_mode            = simple.st_mode;
    kstatx.stx_ino             = simple.st_ino;
    kstatx.stx_size            = simple.st_size;
    kstatx.stx_blocks          = simple.st_blocks;
    kstatx.stx_attributes_mask = 0;

    kstatx.stx_atime.tv_sec  = (long)simple.st_atim.tv_sec;
    kstatx.stx_atime.tv_nsec = simple.st_atim.tv_nsec;

    kstatx.stx_btime.tv_sec  = (long)simple.st_ctim.tv_sec;
    kstatx.stx_btime.tv_nsec = simple.st_ctim.tv_nsec;

    kstatx.stx_ctime.tv_sec  = (long)simple.st_ctim.tv_sec;
    kstatx.stx_ctime.tv_nsec = simple.st_ctim.tv_nsec;

    kstatx.stx_mtime.tv_sec  = (long)simple.st_mtim.tv_sec;
    kstatx.stx_mtime.tv_nsec = simple.st_mtim.tv_nsec;
    kstatx.stx_rdev_major    = linux_major((uint64_t)simple.st_rdev);
    kstatx.stx_rdev_minor    = linux_minor((uint64_t)simple.st_rdev);

    if (!copy_to_user_pagedir(current_user_pagedir(), buff, &kstatx, sizeof(kstatx))) return SYSCALL_FAULT_(EFAULT);
    return 0;
}

sys_(pipe2, int *pipefd, uint64_t flags)
{
    /* fs/pipefs.c */
    extern vfs_node_t pipefs_root;
    extern int        pipefd_id;
    extern int        pipefs_id;
    static uint64_t   pipe_inode_next = 1;

    if ((flags & ~(O_CLOEXEC | O_NONBLOCK)) != 0) return SYSCALL_FAULT_(EINVAL);
    if (pipefs_root == NULL) return SYSCALL_FAULT_(ENOSYS);
    if (pipefd == NULL) return SYSCALL_FAULT_(EINVAL);
    bool kernel_pipefd = regs == NULL;
    if (!kernel_pipefd && !user_range_mapped(current_user_pagedir(), pipefd, sizeof(int) * 2))
        return SYSCALL_FAULT_(EFAULT);

    char buf[16];
    sprintf(buf, "pipe%d", pipefd_id++);

    vfs_node_t node_input = vfs_node_alloc(pipefs_root, buf);
    node_input->type      = file_pipe;
    node_input->fsid      = pipefs_id;
    pipefs_root->mode = 0700;

    sprintf(buf, "pipe%d", pipefd_id++);
    vfs_node_t node_output = vfs_node_alloc(pipefs_root, buf);
    node_output->type      = file_pipe;
    node_output->fsid      = pipefs_id;
    pipefs_root->mode = 0700;

    uint64_t pipe_inode = pipe_inode_next++;
    node_input->inode   = pipe_inode;
    node_output->inode  = pipe_inode;
    node_input->dev     = PIEFS_REGISTER_ID;
    node_output->dev    = PIEFS_REGISTER_ID;

    pipe_info_t *info = (pipe_info_t *)malloc(sizeof(pipe_info_t));
    memset(info, 0, sizeof(pipe_info_t));
    info->buf       = (char*)calloc(1, PIPE_BUFF);
    info->read_fds  = 1;
    info->write_fds = 1;
    info->ptr       = 0;
    info->lock      = SPIN_INIT;

    pipe_specific_t *read_spec = (pipe_specific_t *)malloc(sizeof(pipe_specific_t));
    read_spec->write           = false;
    read_spec->info            = info;
    read_spec->node            = node_input;

    pipe_specific_t *write_spec = (pipe_specific_t *)malloc(sizeof(pipe_specific_t));
    write_spec->write           = true;
    write_spec->info            = info;
    write_spec->node            = node_output;

    info->read_spec  = read_spec;
    info->write_spec = write_spec;

    node_input->handle  = read_spec;
    node_output->handle = write_spec;

    lock_queue     *queue     = get_current_task()->parent_group->file_open;
    fd_file_handle *handle_in = (fd_file_handle*)malloc(sizeof(fd_file_handle));
    handle_in->node           = node_input;
    handle_in->offset         = 0;
    handle_in->flags          = (flags & ~O_ACCMODE) | O_RDONLY;
    handle_in->node->flags    = handle_in->flags;
    handle_in->fd             = queue_enqueue_lowest(queue, handle_in);

    fd_file_handle *handle_out = (fd_file_handle*)malloc(sizeof(fd_file_handle));
    handle_out->node           = node_output;
    handle_out->offset         = 0;
    handle_out->flags          = (flags & ~O_ACCMODE) | O_WRONLY;
    handle_out->node->flags    = handle_out->flags;
    handle_out->fd             = queue_enqueue_lowest(queue, handle_out);

    int kpipefd[2] = {(int)handle_in->fd, (int)handle_out->fd};
    if (kernel_pipefd)
    {
        memcpy(pipefd, kpipefd, sizeof(kpipefd));
    }
    else if (!copy_to_user_pagedir(current_user_pagedir(), pipefd, kpipefd, sizeof(kpipefd)))
    {
        return SYSCALL_FAULT_(EFAULT);
    }

    return 0;
}

sys_(pipe, int *pipefd)
{
    return sys_pipe2(pipefd, 0, 0, 0, 0, 0, regs);
}

sys_(unlink)
{
    char *name = (char *)arg0;
    if (name == NULL) return SYSCALL_FAULT_(EINVAL);
    char *user_path = NULL;
    int copy_ret = copy_string_from_user(&user_path, name, USER_PATH_MAX);
    if (copy_ret < 0) return SYSCALL_FAULT_((int)-copy_ret);

    char      *npath = vfs_cwd_path_build(user_path);
    free(user_path);
    if (npath == NULL) return SYSCALL_FAULT_(ENOMEM);
    vfs_node_t node  = vfs_open_no_follow(npath);
    trace_udev_node("unlink-lookup", npath, node, node != NULL ? 0 : -ENOENT);
    if (node == NULL) { free(npath); return SYSCALL_FAULT_(ENOENT); }
    if (node->type != file_none && node->type != file_symlink &&
        !(node->type & (file_socket | file_pipe | file_block | file_stream)))
    {
        trace_udev_node("unlink-not-file", npath, node, -ENOTDIR);
        vfs_close(node);
        free(npath);
        return SYSCALL_FAULT_(ENOTDIR);
    }
    if (node->type & file_socket)
    {
        unix_unbind_path(npath);
        trace_udev_node("unlink-socket", npath, node, 0);
        vfs_close(node);
        free(npath);
        return 0;
    }
    size_t ret = vfs_delete(node) == VFS_STATUS_SUCCESS ? 0 : SYSCALL_FAULT_(ENOENT);
    if (path_shm_trace_enabled(npath))
    {
        write_serial_fmt("[shm-trace] unlink task=%s path=%s ret=%lld node=%p type=0x%x fsid=%u handle=%p ref=%u\n",
                         trace_task_name(),
                         npath,
                         (long long)ret,
                         node,
                         node->type,
                         node->fsid,
                         node->handle,
                         node->refcount);
    }
    if (trace_udev_path(npath))
        write_serial_fmt("[udev-trace] sys:unlink task=%s path=%s ret=%lld\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         npath,
                         (long long)ret);
    free(npath);
    return ret;
}

sys_(rmdir)
{
    char *name = (char *)arg0;
    if (name == NULL) return SYSCALL_FAULT_(EINVAL);
    char *user_path = NULL;
    int copy_ret = copy_string_from_user(&user_path, name, USER_PATH_MAX);
    if (copy_ret < 0) return SYSCALL_FAULT_((int)-copy_ret);

    char      *n_name = vfs_cwd_path_build(user_path);
    free(user_path);
    if (n_name == NULL) return SYSCALL_FAULT_(ENOMEM);
    vfs_node_t node   = vfs_open_no_follow(n_name);
    trace_udev_node("rmdir-lookup", n_name, node, node != NULL ? 0 : -ENOENT);
    if (node == NULL) { free(n_name); return SYSCALL_FAULT_(ENOENT); }
    if (node->type != file_dir)
    {
        trace_udev_node("rmdir-not-dir", n_name, node, -ENOTDIR);
        vfs_close(node);
        free(n_name);
        return SYSCALL_FAULT_(ENOTDIR);
    }
    size_t ret = vfs_delete(node);
    if (trace_udev_path(n_name))
        write_serial_fmt("[udev-trace] sys:rmdir task=%s path=%s ret=%lld\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         n_name,
                         (long long)ret);
    free(n_name);
    return ret;
}

sys_(unlinkat)
{
    int   dirfd = (int)arg0;
    char *name  = (char *)arg1;
    if (name == NULL) return SYSCALL_FAULT_(EINVAL);
    char *path = NULL;
    int path_ret = resolve_user_path_at(dirfd, name, &path);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);
    if (!path) return -ENOENT;

    vfs_node_t node = vfs_open_no_follow(path);
    trace_udev_node("unlinkat-lookup", path, node, node != NULL ? 0 : -ENOENT);
    if (node == NULL)
    {
        free(path);
        return SYSCALL_FAULT_(ENOENT);
    }
    if (node->type != file_none && node->type != file_symlink &&
        !(node->type & (file_socket | file_pipe | file_block | file_stream)))
    {
        trace_udev_node("unlinkat-not-file", path, node, -ENOTDIR);
        vfs_close(node);
        free(path);
        return SYSCALL_FAULT_(ENOTDIR);
    }

    if (node->type & file_socket)
    {
        unix_unbind_path(path);
        trace_udev_node("unlinkat-socket", path, node, 0);
        vfs_close(node);
        free(path);
        return 0;
    }

    uint64_t ret = vfs_delete(node) == VFS_STATUS_SUCCESS ? 0 : SYSCALL_FAULT_(ENOENT);
    if (path_shm_trace_enabled(path))
    {
        write_serial_fmt("[shm-trace] unlinkat task=%s dirfd=%d path=%s ret=%lld node=%p type=0x%x fsid=%u handle=%p ref=%u\n",
                         trace_task_name(),
                         dirfd,
                         path,
                         (long long)ret,
                         node,
                         node->type,
                         node->fsid,
                         node->handle,
                         node->refcount);
    }
    if (trace_udev_path(path))
        write_serial_fmt("[udev-trace] sys:unlinkat task=%s dirfd=%d path=%s ret=%lld\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         dirfd,
                         path,
                         (long long)ret);
    free(path);
    return ret;
}

sys_(access, char *filename)
{
    if (filename == NULL) return SYSCALL_FAULT_(EINVAL);
    char *user_path = NULL;
    int ret = copy_string_from_user(&user_path, filename, USER_PATH_MAX);
    if (ret < 0) return SYSCALL_FAULT_((int)-ret);

    char *path = vfs_cwd_path_build(user_path);
    free(user_path);
    if (path == NULL) return SYSCALL_FAULT_(ENOMEM);

    struct stat buf;
    uint64_t stat_ret = stat_kernel_path(path, &buf);
    if (trace_udev_path(path))
    {
        write_serial_fmt("[udev-trace] sys:access task=%s path=%s ret=%lld mode=0%llo rdev=%llu\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         path,
                         (long long)stat_ret,
                         (unsigned long long)buf.st_mode,
                         (unsigned long long)buf.st_rdev);
    }
    if (busybox_debug_current_linux_abi())
    {
        write_serial_fmt("[busybox-debug] access path=%s ret=%lld\n", path, (long long)stat_ret);
    }
    free(path);
    return stat_ret;
}

sys_(faccessat)
{
    int      dirfd    = arg0;
    char    *pathname = (char *)arg1;
    uint64_t mode     = arg2;
    (void)mode;
    if (pathname == NULL) return SYSCALL_FAULT_(EINVAL);

    char *resolved = NULL;
    int path_ret = resolve_user_path_at(dirfd, pathname, &resolved);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);

    struct stat buf;
    uint64_t ret = stat_kernel_path(resolved, &buf);
    if (trace_udev_path(resolved))
    {
        write_serial_fmt("[udev-trace] sys:faccessat task=%s dirfd=%d path=%s mode=0x%llx ret=%lld stat_mode=0%llo rdev=%llu\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         dirfd,
                         resolved,
                         (unsigned long long)mode,
                         (long long)ret,
                         (unsigned long long)buf.st_mode,
                         (unsigned long long)buf.st_rdev);
    }
    if (busybox_debug_current_linux_abi())
    {
        write_serial_fmt("[busybox-debug] faccessat dirfd=%d path=%s mode=0x%llx ret=%lld\n",
                         dirfd,
                         resolved,
                         (unsigned long long)mode,
                         (long long)ret);
    }

    free(resolved);

    return ret;
}

sys_(faccessat2)
{
    uint64_t dirfd    = arg0;
    char    *pathname = (char *)arg1;
    uint64_t mode     = arg2;
    uint64_t flag     = arg3;
    (void)mode;
    (void)flag;
    if (pathname == NULL) return SYSCALL_FAULT_(EINVAL);

    char *resolved = NULL;
    int path_ret = resolve_user_path_at(dirfd, pathname, &resolved);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);

    struct stat buf;
    uint64_t ret = stat_kernel_path(resolved, &buf);
    if (trace_udev_path(resolved))
    {
        write_serial_fmt("[udev-trace] sys:faccessat2 task=%s dirfd=%llu path=%s mode=0x%llx flags=0x%llx ret=%lld stat_mode=0%llo rdev=%llu\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         (unsigned long long)dirfd,
                         resolved,
                         (unsigned long long)mode,
                         (unsigned long long)flag,
                         (long long)ret,
                         (unsigned long long)buf.st_mode,
                         (unsigned long long)buf.st_rdev);
    }
    if (busybox_debug_current_linux_abi())
    {
        write_serial_fmt("[busybox-debug] faccessat2 dirfd=%llu path=%s mode=0x%llx flags=0x%llx ret=%lld\n",
                         (unsigned long long)dirfd,
                         resolved,
                         (unsigned long long)mode,
                         (unsigned long long)flag,
                         (long long)ret);
    }

    free(resolved);

    return ret;
}

sys_(openat)
{
    int      dirfd = arg0;
    char    *name  = (char *)arg1;
    uint64_t flags = arg2;
    uint64_t mode  = arg3;

    uint64_t start_ns = bootNanoTime();
    char *path = NULL;
    int path_ret = resolve_user_path_at(dirfd, name, &path);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);

    uint64_t ret = open_kernel_path(path, flags, mode);
    trace_slow_path_syscall("openat", dirfd, path, flags, (int64_t)ret, bootNanoTime() - start_ns);
    if (trace_udev_path(path))
    {
        write_serial_fmt("[udev-trace] sys:openat task=%s dirfd=%d path=%s flags=0x%llx mode=0%llo ret=%lld\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         dirfd,
                         path,
                         (unsigned long long)flags,
                         (unsigned long long)mode,
                         (long long)ret);
    }

    free(path);

    return ret;
}

sys_(mkdirat, int dirfd, char *pathname, uint64_t mode)
{
    (void)mode;
    if (pathname == NULL) return SYSCALL_FAULT_(EINVAL);

    char *resolved = NULL;
    int path_ret = resolve_user_path_at(dirfd, pathname, &resolved);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);

    errno_t ret = vfs_mkdir(resolved);
    if (trace_udev_path(resolved))
        write_serial_fmt("[udev-trace] sys:mkdirat task=%s dirfd=%d path=%s mode=0%llo ret=%d\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         dirfd,
                         resolved,
                         (unsigned long long)mode,
                         ret);
    free(resolved);
    return ret == VFS_STATUS_SUCCESS ? 0 : SYSCALL_FAULT_(EIO);
}

sys_(mknodat, int dirfd, char *pathname, uint64_t mode, uint64_t dev)
{
    if (pathname == NULL) return SYSCALL_FAULT_(EINVAL);

    uint32_t file_type = (uint32_t)mode & S_IFMT;
    if (file_type != 0 && file_type != S_IFREG && file_type != S_IFCHR && file_type != S_IFBLK &&
        file_type != S_IFIFO && file_type != S_IFSOCK)
    {
        return SYSCALL_FAULT_(EINVAL);
    }
    if ((file_type == S_IFCHR || file_type == S_IFBLK) && current_uid() != 0)
        return SYSCALL_FAULT_(EPERM);

    pcb_t process = get_current_task() != NULL ? get_current_task()->parent_group : NULL;
    uint32_t create_mode = (uint32_t)mode;
    create_mode = (create_mode & S_IFMT) | ((create_mode & 07777) & ~(process != NULL ? process->umask : 0));

    char *resolved = NULL;
    int path_ret = resolve_user_path_at(dirfd, pathname, &resolved);
    if (path_ret < 0) return SYSCALL_FAULT_(-path_ret);

    vfs_node_t existing = vfs_open_no_follow(resolved);
    if (existing != NULL)
    {
        vfs_close(existing);
        free(resolved);
        return SYSCALL_FAULT_(EEXIST);
    }

    errno_t ret = vfs_mknod(resolved, create_mode, dev);
    if (ret == EOK)
    {
        vfs_node_t node = vfs_open_no_follow(resolved);
        if (node != NULL)
        {
            stamp_node_owner(node);
            vfs_close(node);
        }
    }
    if (trace_udev_path(resolved))
        write_serial_fmt("[udev-trace] sys:mknodat task=%s dirfd=%d path=%s mode=0%o dev=%llu ret=%d\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         dirfd,
                         resolved,
                         create_mode,
                         (unsigned long long)dev,
                         ret);
    free(resolved);

    if (ret < 0) return SYSCALL_FAULT_(-ret);
    return ret == EOK ? 0 : SYSCALL_FAULT_(EIO);
}

static uint64_t xattr_check_name(const char *name)
{
    char *kname = NULL;
    int ret = copy_string_from_user(&kname, name, USER_PATH_MAX);
    if (ret < 0) return SYSCALL_FAULT_((int)-ret);
    free(kname);
    return 0;
}

static uint64_t xattr_check_path(char *path, bool no_follow)
{
    char *resolved = NULL;
    int path_ret = resolve_user_path_at(AT_FDCWD, path, &resolved);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);

    vfs_node_t node = no_follow ? vfs_open_no_follow(resolved) : vfs_open(resolved);
    free(resolved);
    if (node == NULL) return SYSCALL_FAULT_(ENOENT);
    vfs_close(node);
    return 0;
}

static uint64_t xattr_check_fd(int fd)
{
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL || handle->node == NULL) return SYSCALL_FAULT_(EBADF);
    return 0;
}

static uint64_t xattr_check_user_buffer(const void *buffer, size_t size)
{
    if (size == 0) return 0;
    if (buffer == NULL) return SYSCALL_FAULT_(EFAULT);
    if (!user_range_mapped(current_user_pagedir(), buffer, size)) return SYSCALL_FAULT_(EFAULT);
    return 0;
}

static uint64_t xattr_check_path_and_name(char *path, const char *name, bool no_follow)
{
    uint64_t ret = xattr_check_path(path, no_follow);
    if ((int64_t)ret < 0) return ret;
    return xattr_check_name(name);
}

sys_(setxattr, char *path, const char *name, const void *value, size_t size, int flags)
{
    (void)flags;
    uint64_t ret = xattr_check_path_and_name(path, name, false);
    if ((int64_t)ret < 0) return ret;
    ret = xattr_check_user_buffer(value, size);
    if ((int64_t)ret < 0) return ret;
    return SYSCALL_FAULT_(EOPNOTSUPP);
}

sys_(lsetxattr, char *path, const char *name, const void *value, size_t size, int flags)
{
    (void)flags;
    uint64_t ret = xattr_check_path_and_name(path, name, true);
    if ((int64_t)ret < 0) return ret;
    ret = xattr_check_user_buffer(value, size);
    if ((int64_t)ret < 0) return ret;
    return SYSCALL_FAULT_(EOPNOTSUPP);
}

sys_(fsetxattr, int fd, const char *name, const void *value, size_t size, int flags)
{
    (void)flags;
    uint64_t ret = xattr_check_fd(fd);
    if ((int64_t)ret < 0) return ret;
    ret = xattr_check_name(name);
    if ((int64_t)ret < 0) return ret;
    ret = xattr_check_user_buffer(value, size);
    if ((int64_t)ret < 0) return ret;
    return SYSCALL_FAULT_(EOPNOTSUPP);
}

sys_(getxattr, char *path, const char *name, void *value, size_t size)
{
    uint64_t ret = xattr_check_path_and_name(path, name, false);
    if ((int64_t)ret < 0) return ret;
    ret = xattr_check_user_buffer(value, size);
    if ((int64_t)ret < 0) return ret;
    return SYSCALL_FAULT_(ENODATA);
}

sys_(lgetxattr, char *path, const char *name, void *value, size_t size)
{
    uint64_t ret = xattr_check_path_and_name(path, name, true);
    if ((int64_t)ret < 0) return ret;
    ret = xattr_check_user_buffer(value, size);
    if ((int64_t)ret < 0) return ret;
    return SYSCALL_FAULT_(ENODATA);
}

sys_(fgetxattr, int fd, const char *name, void *value, size_t size)
{
    uint64_t ret = xattr_check_fd(fd);
    if ((int64_t)ret < 0) return ret;
    ret = xattr_check_name(name);
    if ((int64_t)ret < 0) return ret;
    ret = xattr_check_user_buffer(value, size);
    if ((int64_t)ret < 0) return ret;
    return SYSCALL_FAULT_(ENODATA);
}

sys_(listxattr, char *path, char *list, size_t size)
{
    uint64_t ret = xattr_check_path(path, false);
    if ((int64_t)ret < 0) return ret;
    return xattr_check_user_buffer(list, size);
}

sys_(llistxattr, char *path, char *list, size_t size)
{
    uint64_t ret = xattr_check_path(path, true);
    if ((int64_t)ret < 0) return ret;
    return xattr_check_user_buffer(list, size);
}

sys_(flistxattr, int fd, char *list, size_t size)
{
    uint64_t ret = xattr_check_fd(fd);
    if ((int64_t)ret < 0) return ret;
    return xattr_check_user_buffer(list, size);
}

sys_(removexattr, char *path, const char *name)
{
    uint64_t ret = xattr_check_path_and_name(path, name, false);
    if ((int64_t)ret < 0) return ret;
    return SYSCALL_FAULT_(EOPNOTSUPP);
}

sys_(lremovexattr, char *path, const char *name)
{
    uint64_t ret = xattr_check_path_and_name(path, name, true);
    if ((int64_t)ret < 0) return ret;
    return SYSCALL_FAULT_(EOPNOTSUPP);
}

sys_(fremovexattr, int fd, const char *name)
{
    uint64_t ret = xattr_check_fd(fd);
    if ((int64_t)ret < 0) return ret;
    ret = xattr_check_name(name);
    if ((int64_t)ret < 0) return ret;
    return SYSCALL_FAULT_(EOPNOTSUPP);
}

sys_(copy_file_range, int fd_in, uint64_t *off_in, int fd_out, uint64_t *off_out, size_t len, uint64_t flags)
{
    if (flags != 0) { return SYSCALL_FAULT_(EINVAL); }
    if (len == 0) return 0;

    pcb_t process = get_current_task()->parent_group;
    page_directory_t *pagedir = process->pagedir;
    fd_file_handle *src_handle =  (fd_file_handle*)queue_get(process->file_open, fd_in);
    fd_file_handle *dst_handle =  (fd_file_handle*)queue_get(process->file_open, fd_out);
    if (src_handle == NULL || dst_handle == NULL) { return SYSCALL_FAULT_(EBADF); }
    if (src_handle->node == NULL || dst_handle->node == NULL) return SYSCALL_FAULT_(EBADF);
    if (src_handle->node->type & (file_socket | file_pipe) || dst_handle->node->type & (file_socket | file_pipe))
        return SYSCALL_FAULT_(EINVAL);

    uint64_t src_offset = src_handle->offset;
    uint64_t dst_offset = dst_handle->offset;
    if (off_in != NULL && !copy_from_user_pagedir(pagedir, &src_offset, off_in, sizeof(src_offset)))
        return SYSCALL_FAULT_(EFAULT);
    if (off_out != NULL && !copy_from_user_pagedir(pagedir, &dst_offset, off_out, sizeof(dst_offset)))
        return SYSCALL_FAULT_(EFAULT);

    if (src_handle->node->size != (uint64_t)-1 && src_offset >= src_handle->node->size) return 0;

    size_t remaining = len;
    if (src_handle->node->size != (uint64_t)-1)
    {
        uint64_t available = src_handle->node->size - src_offset;
        if ((uint64_t)remaining > available) remaining = (size_t)available;
    }

    uint8_t *buffer = (uint8_t *)malloc(SENDFILE_BUF_SIZE);
    if (buffer == NULL) return SYSCALL_FAULT_(ENOMEM);

    size_t copy_total = 0;
    while (remaining > 0)
    {
        size_t chunk = remaining < SENDFILE_BUF_SIZE ? remaining : SENDFILE_BUF_SIZE;
        size_t got = vfs_read(src_handle->node, buffer, src_offset, chunk);
        if (got == (size_t)VFS_STATUS_FAILED)
        {
            free(buffer);
            return copy_total > 0 ? copy_total : SYSCALL_FAULT_(EIO);
        }
        if (got == 0) break;

        size_t wrote = vfs_write(dst_handle->node, buffer, dst_offset, got);
        if (wrote == (size_t)VFS_STATUS_FAILED)
        {
            free(buffer);
            return copy_total > 0 ? copy_total : SYSCALL_FAULT_(EIO);
        }
        if (wrote == 0) break;

        src_offset += wrote;
        dst_offset += wrote;
        copy_total += wrote;
        remaining -= wrote;
        if (wrote < got) break;
    }

    vfs_update(dst_handle->node);
    free(buffer);

    if (off_in != NULL)
    {
        if (!copy_to_user_pagedir(pagedir, off_in, &src_offset, sizeof(src_offset))) return SYSCALL_FAULT_(EFAULT);
    }
    else
    {
        src_handle->offset = (size_t)src_offset;
    }

    if (off_out != NULL)
    {
        if (!copy_to_user_pagedir(pagedir, off_out, &dst_offset, sizeof(dst_offset))) return SYSCALL_FAULT_(EFAULT);
    }
    else
    {
        dst_handle->offset = (size_t)dst_offset;
    }

    return copy_total;
}

sys_(pread, int fd, uint8_t *buffer, size_t size, uint64_t offset)
{
    if (unlikely(fd < 0 || buffer == NULL)) return SYSCALL_FAULT_(EINVAL);
    if (unlikely(size == 0)) return 0;

    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL || handle->node == NULL) return SYSCALL_FAULT_(EBADF);
    if (handle->node->type & file_socket) return SYSCALL_FAULT_(ESPIPE);
    if (handle->node->type & file_pipe) return SYSCALL_FAULT_(ESPIPE);

    if (handle->node->size != (uint64_t)-1 && offset >= handle->node->size) return 0;

    int64_t ret = read_to_user_buffer(handle, buffer, size, false, (size_t)offset, false);
    return ret < 0 ? SYSCALL_FAULT_((int)-ret) : (uint64_t)ret;
}

sys_(pwrite, int fd, uint8_t *buffer, size_t size, int64_t offset)
{
    if (unlikely(fd < 0 || buffer == NULL)) return SYSCALL_FAULT_(EINVAL);
    if (unlikely(size == 0)) return 0;
    if (unlikely(offset < 0)) return SYSCALL_FAULT_(EINVAL);

    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL || handle->node == NULL) return SYSCALL_FAULT_(EBADF);
    if (handle->node->type & file_socket) return SYSCALL_FAULT_(ESPIPE);
    if (handle->node->type & file_pipe) return SYSCALL_FAULT_(ESPIPE);

    size_t old_offset = handle->offset;
    handle->offset = (size_t)offset;
    int64_t ret = write_from_user_buffer(handle, buffer, size, false);
    handle->offset = old_offset;
    return ret < 0 ? SYSCALL_FAULT_((int)-ret) : (uint64_t)ret;
}

sys_(mount, char *dev_name, char *dir_name, char *type, uint64_t flags, void *data)
{
    if (dir_name == NULL) return SYSCALL_FAULT_(EINVAL);

    char *udir_name = NULL;
    int copy_ret = copy_string_from_user(&udir_name, dir_name, USER_PATH_MAX);
    if (copy_ret < 0) return SYSCALL_FAULT_((int)-copy_ret);

    char      *ndir_name = vfs_cwd_path_build(udir_name);
    free(udir_name);
    if (ndir_name == NULL) return SYSCALL_FAULT_(ENOMEM);
    vfs_node_t dir       = vfs_open((const char *)ndir_name);
    trace_udev_node("mount-dir", ndir_name, dir, dir != NULL ? 0 : -ENOENT);
    if (!dir)
    {
        if (path_shm_trace_enabled(ndir_name))
        {
            write_serial_fmt("[shm-trace] mount task=%s target=%s ret=-ENOENT\n",
                             trace_task_name(),
                             ndir_name);
        }
        free(ndir_name);
        return SYSCALL_FAULT_(ENOENT);
    }

    if (flags & MS_MOVE)
    {
        if (flags & (MS_REMOUNT | MS_BIND))
        {
            free(ndir_name);
            return SYSCALL_FAULT_(EINVAL);
        }
        if (dev_name == NULL) { free(ndir_name); return SYSCALL_FAULT_(EINVAL); }
        char *udev_name = NULL;
        copy_ret = copy_string_from_user(&udev_name, dev_name, USER_PATH_MAX);
        if (copy_ret < 0) { free(ndir_name); return SYSCALL_FAULT_((int)-copy_ret); }
        char      *old_root_p = vfs_cwd_path_build(udev_name);
        free(udev_name);
        if (old_root_p == NULL) { free(ndir_name); return SYSCALL_FAULT_(ENOMEM); }
        vfs_node_t old_root   = vfs_open(old_root_p);
        trace_udev_node("mount-move-src", old_root_p, old_root, old_root != NULL ? 0 : -EINVAL);
        free(old_root_p);
        if (old_root == NULL || !old_root->is_mount) return SYSCALL_FAULT_(EINVAL);
        if (dir != rootdir) list_append(dir->parent->child, old_root);
        char *nb       = old_root->name;
        old_root->name = dir->name;
        dir->name      = nb;
        list_append(old_root->parent->child, dir);

        list_delete(old_root->parent->child, old_root);
        if (dir != rootdir)
            list_delete(dir->parent->child, dir);
        else
            rootdir = old_root;

        vfs_node_t parent = dir->parent;
        dir->parent       = old_root->parent;
        old_root->parent  = parent;

        vfs_close(old_root);
        vfs_close(dir);
        if (trace_udev_path(ndir_name))
            write_serial_fmt("[udev-trace] sys:mount-move task=%s target=%s flags=0x%llx ret=0\n",
                             get_current_task() != NULL ? get_current_task()->name : "(null)",
                             ndir_name,
                             (unsigned long long)flags);
        return 0;
    }

    if (type == NULL) return SYSCALL_FAULT_(EINVAL);

    char            *ndev_name = NULL;
    char            *udev_name = NULL;
    char            *ktype = NULL;
    copy_ret = copy_string_from_user(&ktype, type, USER_PATH_MAX);
    if (copy_ret < 0) { free(ndir_name); return SYSCALL_FAULT_((int)-copy_ret); }
    vfs_filesystem_t filesystem = get_filesystem(ktype);
    if (path_shm_trace_enabled(ndir_name))
    {
        write_serial_fmt("[shm-trace] mount-begin task=%s target=%s type=%s flags=0x%llx fs=%s\n",
                         trace_task_name(),
                         ndir_name,
                         ktype,
                         (unsigned long long)flags,
                         filesystem != NULL ? filesystem->name : "(null)");
    }
    free(ktype);
    if (filesystem == NULL) { free(ndir_name); return SYSCALL_FAULT_(EINVAL); }
    if (is_virtual_fs((const char *)(uintptr_t)filesystem->id))
    {
        ndev_name = (char *)(uintptr_t)filesystem->id;
        goto mount;
    }

    if (dev_name == NULL) { free(ndir_name); return SYSCALL_FAULT_(EINVAL); }
    copy_ret = copy_string_from_user(&udev_name, dev_name, USER_PATH_MAX);
    if (copy_ret < 0) { free(ndir_name); return SYSCALL_FAULT_((int)-copy_ret); }
    ndev_name = vfs_cwd_path_build(udev_name);
    free(udev_name);
    if (ndev_name == NULL) { free(ndir_name); return SYSCALL_FAULT_(ENOMEM); }
mount:
    if (vfs_mount((const char *)ndev_name, dir) == VFS_STATUS_FAILED)
    {
        if (path_shm_trace_enabled(ndir_name))
        {
            write_serial_fmt("[shm-trace] mount task=%s source=%s target=%s flags=0x%llx ret=-ENOENT node=%p type=0x%x fsid=%u handle=%p\n",
                             trace_task_name(),
                             filesystem->id != 0 ? "(virtual)" : (ndev_name != NULL ? ndev_name : "(null)"),
                             ndir_name,
                             (unsigned long long)flags,
                             dir,
                             dir != NULL ? dir->type : 0,
                             dir != NULL ? dir->fsid : 0,
                             dir != NULL ? dir->handle : NULL);
        }
        if (trace_udev_path(ndir_name))
            write_serial_fmt("[udev-trace] sys:mount task=%s source=%s target=%s flags=0x%llx ret=-ENOENT\n",
                             get_current_task() != NULL ? get_current_task()->name : "(null)",
                             filesystem->id != 0 ? "(virtual)" : (ndev_name != NULL ? ndev_name : "(null)"),
                             ndir_name,
                             (unsigned long long)flags);
        free(ndir_name);
        if (filesystem->id == 0) free(ndev_name);
        return SYSCALL_FAULT_(ENOENT);
    }
    if (path_shm_trace_enabled(ndir_name))
    {
        write_serial_fmt("[shm-trace] mount task=%s source=%s target=%s flags=0x%llx ret=0 node=%p type=0x%x fsid=%u handle=%p\n",
                         trace_task_name(),
                         filesystem->id != 0 ? "(virtual)" : (ndev_name != NULL ? ndev_name : "(null)"),
                         ndir_name,
                         (unsigned long long)flags,
                         dir,
                         dir != NULL ? dir->type : 0,
                         dir != NULL ? dir->fsid : 0,
                         dir != NULL ? dir->handle : NULL);
    }
    if (trace_udev_path(ndir_name))
        write_serial_fmt("[udev-trace] sys:mount task=%s source=%s target=%s flags=0x%llx ret=0\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         filesystem->id != 0 ? "(virtual)" : (ndev_name != NULL ? ndev_name : "(null)"),
                         ndir_name,
                         (unsigned long long)flags);
    free(ndir_name);
    if (filesystem->id == 0) free(ndev_name);
    return 0;
}

sys_(setpgid, int pid, int pgid)
{
    pcb_t process = pid == 0 ? get_current_task()->parent_group : found_pcb(pid);
    if (process == NULL || process->status == DEATH) { return SYSCALL_FAULT_(ESRCH); }
    if (pgid == 0) { pgid = process->pid; }
    process->pgid = pgid;

    // Keep the controlling tty foreground pgrp in sync for Linux userland job control.
    tcb_t current = get_current_task();
    if (current != NULL && current->parent_group == process)
    {
        for (int fd = 0; fd <= 2; fd++)
        {
            fd_file_handle *handle = (fd_file_handle *)queue_get(process->file_open, fd);
            if (handle == NULL || handle->node == NULL) continue;
            vfs_ioctl(handle->node, TIOCSPGRP, &pgid);
        }
    }
    return 0;
}

sys_(getpgid)
{
    size_t pid     = arg0;
    pcb_t  process = pid == 0 ? get_current_task()->parent_group : found_pcb(pid);
    if (process == NULL || process->status == DEATH) { return SYSCALL_FAULT_(ESRCH); }
    return process->pgid;
}

sys_(setsid)
{
    pcb_t process = get_current_task()->parent_group;
    if (process == NULL) return SYSCALL_FAULT_(ESRCH);
    if (process->pid == process->pgid) return SYSCALL_FAULT_(EPERM);
    process->sid  = process->pid;
    process->pgid = process->pid;
    return process->pid;
}

sys_(getsid, int pid)
{
    pcb_t process = pid == 0 ? get_current_task()->parent_group : found_pcb(pid);
    if (process == NULL || process->status == DEATH) return SYSCALL_FAULT_(ESRCH);
    return process->sid;
}


sys_(getgroups, int count, int *gid_list)
{
    if (count < 0) return SYSCALL_FAULT_(EINVAL);
    if (count > 0)
    {
        if (gid_list == NULL) return SYSCALL_FAULT_(EINVAL);
        int gid = (int)current_gid();
        if (!copy_to_user_pagedir(current_user_pagedir(), gid_list, &gid, sizeof(gid)))
            return SYSCALL_FAULT_(EFAULT);
        return 1;
    }
    return 1;
}

sys_(setgroups, int count, const int *gid_list)
{
    if (count < 0) return SYSCALL_FAULT_(EINVAL);
    if (count > 65536) return SYSCALL_FAULT_(EINVAL);
    if (count > 0 && gid_list == NULL) return SYSCALL_FAULT_(EINVAL);
    if (count > 0 && !user_range_mapped(current_user_pagedir(), gid_list, sizeof(int) * (size_t)count))
        return SYSCALL_FAULT_(EFAULT);
    return current_uid() == 0 ? 0 : SYSCALL_FAULT_(EPERM);
}

sys_(flock, int fd, int operation)
{
    if ((operation & ~(1 | 2 | 4 | 8)) != 0) return SYSCALL_FAULT_(EINVAL);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL || handle->node == NULL) return SYSCALL_FAULT_(EBADF);
    return 0;
}

sys_(chroot, char *path)
{
    if (path == NULL) return SYSCALL_FAULT_(EINVAL);

    char *kpath = NULL;
    int ret = copy_string_from_user(&kpath, path, USER_PATH_MAX);
    if (ret < 0) return SYSCALL_FAULT_((int)-ret);

    char *resolved = vfs_cwd_path_build(kpath);
    free(kpath);
    if (resolved == NULL) return SYSCALL_FAULT_(ENOMEM);

    vfs_node_t node = vfs_open(resolved);
    free(resolved);
    if (node == NULL) return SYSCALL_FAULT_(ENOENT);

    bool is_dir = (node->type & file_dir) != 0;
    vfs_close(node);
    if (!is_dir) return SYSCALL_FAULT_(ENOTDIR);
    return current_uid() == 0 ? 0 : SYSCALL_FAULT_(EPERM);
}

char *get_parent_path(const char *path) {
    if (!path || !*path) return strdup(".");

    char *copy = strdup(path);
    if (!copy) return NULL;

    char *last_slash = strrchr(copy, '/');

    if (last_slash && last_slash != copy) {
        *last_slash = '\0';
    } else if (last_slash == copy) {
        copy[1] = '\0';
    } else {
        free(copy);
        return strdup(".");
    }

    return copy;
}


sys_(rename, char *oldpath, char *newpath)
{
    if (!oldpath || !newpath) return SYSCALL_FAULT_(EINVAL);
    char *uoldpath = NULL;
    char *unewpath = NULL;
    int copy_ret = copy_string_from_user(&uoldpath, oldpath, USER_PATH_MAX);
    if (copy_ret < 0) return SYSCALL_FAULT_((int)-copy_ret);
    copy_ret = copy_string_from_user(&unewpath, newpath, USER_PATH_MAX);
    if (copy_ret < 0) { free(uoldpath); return SYSCALL_FAULT_((int)-copy_ret); }

    char      *noldpath = vfs_cwd_path_build(uoldpath);
    char      *nnewpath = vfs_cwd_path_build(unewpath);
    free(uoldpath);
    free(unewpath);
    if (noldpath == NULL || nnewpath == NULL)
    {
        free(noldpath);
        free(nnewpath);
        return SYSCALL_FAULT_(ENOMEM);
    }
    vfs_node_t oldnode  = vfs_open_no_follow(noldpath);
    trace_udev_node("rename-old", noldpath, oldnode, oldnode != NULL ? 0 : -ENOENT);
    if (!oldnode)
    {
        free(noldpath);
        free(nnewpath);
        return SYSCALL_FAULT_(ENOENT);
    }
    vfs_node_t newnode = vfs_open_no_follow(nnewpath);
    trace_udev_node("rename-new", nnewpath, newnode, newnode != NULL ? 0 : -ENOENT);
    if (newnode == oldnode)
    {
        vfs_close(newnode);
        vfs_close(oldnode);
        free(noldpath);
        free(nnewpath);
        return 0;
    }
    if (newnode) { vfs_delete(newnode); }
    size_t     ret    = vfs_rename(oldnode, nnewpath) == VFS_STATUS_SUCCESS ? 0 : SYSCALL_FAULT_(ENOENT);
    if (trace_udev_path(noldpath) || trace_udev_path(nnewpath))
        write_serial_fmt("[udev-trace] sys:rename task=%s old=%s new=%s ret=%lld\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         noldpath,
                         nnewpath,
                         (long long)ret);
    char      *parent = get_parent_path(nnewpath);
    vfs_node_t parent_dir = vfs_open(parent);
    if (!parent_dir)
    {
        free(parent);
        ret = SYSCALL_FAULT_(ENOENT);
        goto end_rename;
    }
    vfs_close(parent_dir); // 更新父目录的信息
    free(parent);
end_rename:
    vfs_close(oldnode);
    free(noldpath);
    free(nnewpath);
    return ret;
}

sys_(renameat, int olddirfd, char *oldpath, int newdirfd, char *newpath)
{
    if (oldpath == NULL || newpath == NULL) return SYSCALL_FAULT_(EINVAL);

    char *resolved_old = NULL;
    char *resolved_new = NULL;
    int path_ret = resolve_user_path_at(olddirfd, oldpath, &resolved_old);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);
    path_ret = resolve_user_path_at(newdirfd, newpath, &resolved_new);
    if (path_ret < 0)
    {
        free(resolved_old);
        return SYSCALL_FAULT_((int)-path_ret);
    }

    vfs_node_t oldnode = vfs_open_no_follow(resolved_old);
    trace_udev_node("renameat-old", resolved_old, oldnode, oldnode != NULL ? 0 : -ENOENT);
    if (!oldnode)
    {
        free(resolved_old);
        free(resolved_new);
        return SYSCALL_FAULT_(ENOENT);
    }

    vfs_node_t newnode = vfs_open_no_follow(resolved_new);
    trace_udev_node("renameat-new", resolved_new, newnode, newnode != NULL ? 0 : -ENOENT);
    if (newnode == oldnode)
    {
        vfs_close(newnode);
        vfs_close(oldnode);
        free(resolved_old);
        free(resolved_new);
        return 0;
    }
    if (newnode) { vfs_delete(newnode); }

    uint64_t ret = vfs_rename(oldnode, resolved_new) == VFS_STATUS_SUCCESS ? 0 : SYSCALL_FAULT_(ENOENT);
    if (trace_udev_path(resolved_old) || trace_udev_path(resolved_new))
        write_serial_fmt("[udev-trace] sys:renameat task=%s olddirfd=%d old=%s newdirfd=%d new=%s ret=%lld\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         olddirfd,
                         resolved_old,
                         newdirfd,
                         resolved_new,
                         (long long)ret);
    vfs_close(oldnode);
    free(resolved_old);
    free(resolved_new);
    return ret;
}

sys_(renameat2, int olddirfd, char *oldpath, int newdirfd, char *newpath, uint32_t flags)
{
    if (flags != 0) return SYSCALL_FAULT_(EOPNOTSUPP);
    return sys_renameat(olddirfd, oldpath, newdirfd, newpath, 0, 0, regs);
}

sys_(symlink, char *name, char *nw)
{
    if (name == NULL || nw == NULL) return SYSCALL_FAULT_(EINVAL);
    char *kname = NULL;
    int copy_ret = copy_string_from_user(&kname, name, USER_PATH_MAX);
    if (copy_ret < 0) return SYSCALL_FAULT_((int)-copy_ret);

    char *knw = NULL;
    int path_ret = resolve_user_path_at(AT_FDCWD, nw, &knw);
    if (path_ret < 0)
    {
        free(kname);
        return SYSCALL_FAULT_((int)-path_ret);
    }

    errno_t ret = vfs_symlink(knw, kname);
    if (trace_udev_path(knw) || trace_udev_path(kname))
        write_serial_fmt("[udev-trace] sys:symlink task=%s link=%s target=%s ret=%d\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         knw,
                         kname,
                         ret);
    free(kname);
    free(knw);
    return ret;
}

sys_(symlinkat, char *target, int newdirfd, char *linkpath)
{
    if (target == NULL || linkpath == NULL) return SYSCALL_FAULT_(EINVAL);

    char *ktarget = NULL;
    int copy_ret = copy_string_from_user(&ktarget, target, USER_PATH_MAX);
    if (copy_ret < 0) return SYSCALL_FAULT_((int)-copy_ret);

    char *klinkpath = NULL;
    int path_ret = resolve_user_path_at(newdirfd, linkpath, &klinkpath);
    if (path_ret < 0)
    {
        free(ktarget);
        return SYSCALL_FAULT_((int)-path_ret);
    }

    errno_t ret = vfs_symlink(klinkpath, ktarget);
    if (trace_udev_path(klinkpath) || trace_udev_path(ktarget))
        write_serial_fmt("[udev-trace] sys:symlinkat task=%s dirfd=%d link=%s target=%s ret=%d\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         newdirfd,
                         klinkpath,
                         ktarget,
                         ret);
    free(ktarget);
    free(klinkpath);
    return ret;
}

sys_(link, char *name, char *nw)
{
    if (name == NULL || nw == NULL) return SYSCALL_FAULT_(EINVAL);
    char *kname = NULL;
    char *knw = NULL;
    int path_ret = resolve_user_path_at(AT_FDCWD, name, &kname);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);
    path_ret = resolve_user_path_at(AT_FDCWD, nw, &knw);
    if (path_ret < 0) { free(kname); return SYSCALL_FAULT_((int)-path_ret); }
    errno_t ret = vfs_link(knw, kname);
    if (trace_udev_path(kname) || trace_udev_path(knw))
        write_serial_fmt("[udev-trace] sys:link task=%s old=%s new=%s ret=%d\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         kname,
                         knw,
                         ret);
    free(kname);
    free(knw);

    return ret;
}

sys_(linkat, int olddirfd, char *oldpath, int newdirfd, char *newpath, int flags)
{
    (void)flags;
    if (oldpath == NULL || newpath == NULL) return SYSCALL_FAULT_(EINVAL);

    char *resolved_old = NULL;
    char *resolved_new = NULL;
    int path_ret = resolve_user_path_at(olddirfd, oldpath, &resolved_old);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);
    path_ret = resolve_user_path_at(newdirfd, newpath, &resolved_new);
    if (path_ret < 0)
    {
        free(resolved_old);
        return SYSCALL_FAULT_((int)-path_ret);
    }

    errno_t ret = vfs_link(resolved_new, resolved_old);
    if (trace_udev_path(resolved_old) || trace_udev_path(resolved_new))
        write_serial_fmt("[udev-trace] sys:linkat task=%s olddirfd=%d old=%s newdirfd=%d new=%s ret=%d\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         olddirfd,
                         resolved_old,
                         newdirfd,
                         resolved_new,
                         ret);
    free(resolved_old);
    free(resolved_new);
    return ret;
}

sys_(umount2)
{
    char *user_path = NULL;
    int ret = copy_string_from_user(&user_path, (char *)arg0, USER_PATH_MAX);
    if (ret < 0) return SYSCALL_FAULT_((int)-ret);

    char *path = normalize_path(user_path);
    free(user_path);
    int flags = arg1;
    (void)flags;
    if (path == NULL) return SYSCALL_FAULT_(ENOMEM);

    uint64_t status = vfs_unmount(path);
    if (status == VFS_STATUS_FAILED) status = SYSCALL_FAULT_(EBUSY);
    if (trace_udev_path(path))
        write_serial_fmt("[udev-trace] sys:umount2 task=%s path=%s flags=0x%x ret=%lld\n",
                         get_current_task() != NULL ? get_current_task()->name : "(null)",
                         path,
                         flags,
                         (long long)status);
    free(path);
    return status;
}

sys_(readlink)
{
    char    *path = (char *)arg0;
    char    *buf  = (char *)arg1;
    uint64_t size = arg2;
    if (path == NULL || buf == NULL || size == 0) { return SYSCALL_FAULT_(EINVAL); }

    uint64_t start_ns = bootNanoTime();
    char *kpath = NULL;
    int ret = copy_string_from_user(&kpath, path, USER_PATH_MAX);
    if (ret < 0) return SYSCALL_FAULT_((int)-ret);

    char *resolved = vfs_cwd_path_build(kpath);
    free(kpath);
    if (resolved == NULL) return SYSCALL_FAULT_(ENOMEM);

    vfs_node_t node = vfs_open_no_follow(resolved);
    trace_udev_node("readlink-lookup", resolved, node, node != NULL ? 0 : -ENOENT);
    if (node == NULL)
    {
        uint64_t fault = SYSCALL_FAULT_(ENOENT);
        trace_slow_path_syscall("readlink", AT_FDCWD, resolved, 0, (int64_t)fault, bootNanoTime() - start_ns);
        free(resolved);
        return fault;
    }
    if (!(node->type & file_symlink))
    {
        uint64_t fault = SYSCALL_FAULT_(EINVAL);
        trace_slow_path_syscall("readlink", AT_FDCWD, resolved, 0, (int64_t)fault, bootNanoTime() - start_ns);
        vfs_close(node);
        free(resolved);
        return SYSCALL_FAULT_(EINVAL);
    }

    size_t copy_size = MIN((size_t)size, USER_PATH_MAX);
    char *kbuf = (char *)calloc(1, copy_size + 1);
    if (kbuf == NULL)
    {
        vfs_close(node);
        free(resolved);
        return SYSCALL_FAULT_(ENOMEM);
    }

    size_t read = vfs_readlink(node, kbuf, copy_size);
    size_t log_len = read != (size_t)VFS_STATUS_FAILED ? MIN(read, copy_size) : 0;
    kbuf[log_len] = '\0';
    if (trace_udev_task())
    {
        write_serial_fmt("[udev-trace] sys:readlink node=%p name=%s read=%lld target=%s\n",
                         node,
                         node->name != NULL ? node->name : "(null)",
                         (long long)read,
                         read != (size_t)VFS_STATUS_FAILED ? kbuf : "");
    }
    uint64_t syscall_ret = read == (size_t)VFS_STATUS_FAILED ? SYSCALL_FAULT_(EIO) : (uint64_t)read;
    trace_slow_path_syscall("readlink", AT_FDCWD, resolved, 0, (int64_t)syscall_ret, bootNanoTime() - start_ns);
    vfs_close(node);
    free(resolved);
    if (read == (size_t)VFS_STATUS_FAILED)
    {
        free(kbuf);
        return SYSCALL_FAULT_(EIO);
    }
    if (!copy_to_user_pagedir(current_user_pagedir(), buf, kbuf, read))
    {
        free(kbuf);
        return SYSCALL_FAULT_(EFAULT);
    }
    free(kbuf);
    return read;
}

sys_(readlinkat, int dirfd, char *path, char *buf, size_t size)
{
    if (path == NULL || buf == NULL || size == 0) return SYSCALL_FAULT_(EINVAL);

    uint64_t start_ns = bootNanoTime();
    char *resolved = NULL;
    int path_ret = resolve_user_path_at(dirfd, path, &resolved);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);

    vfs_node_t node = vfs_open_no_follow(resolved);
    trace_udev_node("readlinkat-lookup", resolved, node, node != NULL ? 0 : -ENOENT);
    if (node == NULL)
    {
        uint64_t fault = SYSCALL_FAULT_(ENOENT);
        trace_slow_path_syscall("readlinkat", dirfd, resolved, 0, (int64_t)fault, bootNanoTime() - start_ns);
        free(resolved);
        return fault;
    }
    if (!(node->type & file_symlink))
    {
        uint64_t fault = SYSCALL_FAULT_(EINVAL);
        trace_slow_path_syscall("readlinkat", dirfd, resolved, 0, (int64_t)fault, bootNanoTime() - start_ns);
        vfs_close(node);
        free(resolved);
        return SYSCALL_FAULT_(EINVAL);
    }

    size_t copy_size = MIN(size, USER_PATH_MAX);
    char *kbuf = (char *)calloc(1, copy_size + 1);
    if (kbuf == NULL)
    {
        vfs_close(node);
        free(resolved);
        return SYSCALL_FAULT_(ENOMEM);
    }

    size_t read = vfs_readlink(node, kbuf, copy_size);
    size_t log_len = read != (size_t)VFS_STATUS_FAILED ? MIN(read, copy_size) : 0;
    kbuf[log_len] = '\0';
    if (trace_udev_task())
    {
        write_serial_fmt("[udev-trace] sys:readlinkat node=%p name=%s read=%lld target=%s\n",
                         node,
                         node->name != NULL ? node->name : "(null)",
                         (long long)read,
                         read != (size_t)VFS_STATUS_FAILED ? kbuf : "");
    }
    uint64_t syscall_ret = read == (size_t)VFS_STATUS_FAILED ? SYSCALL_FAULT_(EIO) : (uint64_t)read;
    trace_slow_path_syscall("readlinkat", dirfd, resolved, 0, (int64_t)syscall_ret, bootNanoTime() - start_ns);
    vfs_close(node);
    free(resolved);
    if (read == (size_t)VFS_STATUS_FAILED)
    {
        free(kbuf);
        return SYSCALL_FAULT_(EIO);
    }
    if (!copy_to_user_pagedir(current_user_pagedir(), buf, kbuf, read))
    {
        free(kbuf);
        return SYSCALL_FAULT_(EFAULT);
    }
    free(kbuf);
    return read;
}

sys_(prlimit64, int pid, uint64_t resource, struct rlimit *new_limit, struct rlimit *old_limit)
{
    (void)resource;
    if (pid != 0)
    {
        pcb_t process = found_pcb(pid);
        if (process == NULL || process->status == DEATH) return SYSCALL_FAULT_(ESRCH);
        if (process != get_current_task()->parent_group) return SYSCALL_FAULT_(EPERM);
    }

    if (new_limit != NULL)
    {
        struct rlimit ignored;
        if (!copy_from_user_pagedir(current_user_pagedir(), &ignored, new_limit, sizeof(ignored)))
            return SYSCALL_FAULT_(EFAULT);
    }

    if (old_limit != NULL)
    {
        struct rlimit current;
        current.rlim_cur = 1024ULL * 1024ULL * 1024ULL;
        current.rlim_max = 1024ULL * 1024ULL * 1024ULL;
        if (!copy_to_user_pagedir(current_user_pagedir(), old_limit, &current, sizeof(current)))
            return SYSCALL_FAULT_(EFAULT);
    }

    return 0;
}

sys_(getrlimit, uint64_t resource, struct rlimit *old_limit)
{
    return sys_prlimit64(0, resource, NULL, old_limit, 0, 0, regs);
}


sys_(ftruncate, int fd, uint64_t length)
{
    if (fd < 0) return SYSCALL_FAULT_(EBADF);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL || handle->node == NULL) return SYSCALL_FAULT_(EBADF);
    if (handle->node->type == file_dir) return SYSCALL_FAULT_(EISDIR);
    anonfs_memfd_t *memfd = sys_fd_memfd(handle);
    if (sys_memfd_resize_sealed(memfd, length, NULL))
    {
        if (fd_shm_trace_enabled(handle))
        {
            write_serial_fmt("[shm-trace] ftruncate task=%s fd=%d len=%llu ret=-EPERM\n",
                             trace_task_name(),
                             fd,
                             (unsigned long long)length);
        }
        return SYSCALL_FAULT_(EPERM);
    }
    errno_t resize_ret = vfs_resize(handle->node, length);
    if (fd_shm_trace_enabled(handle) || (memfd != NULL && task_shm_trace_enabled()))
    {
        char *path = vfs_get_fullpath(handle->node);
        write_serial_fmt("[shm-trace] ftruncate task=%s fd=%d path=%s len=%llu ret=%d node=%p type=0x%x fsid=%u handle=%p size=%llu\n",
                         trace_task_name(),
                         fd,
                         path != NULL ? path : "(null)",
                         (unsigned long long)length,
                         resize_ret,
                         handle->node,
                         handle->node->type,
                         handle->node->fsid,
                         handle->node->handle,
                         (unsigned long long)handle->node->size);
        free(path);
    }
    if (resize_ret != VFS_STATUS_SUCCESS) return SYSCALL_FAULT_(EIO);
    if (handle->offset > length) handle->offset = length;
    return 0;
}

sys_(fallocate, int fd, int mode, int64_t offset, int64_t len)
{
    if (fd < 0) return SYSCALL_FAULT_(EBADF);
    if (offset < 0 || len <= 0) return SYSCALL_FAULT_(EINVAL);

    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL || handle->node == NULL) return SYSCALL_FAULT_(EBADF);
    if (handle->node->type == file_dir) return SYSCALL_FAULT_(EISDIR);
    if (handle->node->size == (uint64_t)-1) return SYSCALL_FAULT_(EINVAL);

    uint64_t start = (uint64_t)offset;
    uint64_t length = (uint64_t)len;
    if (start > UINT64_MAX - length) return SYSCALL_FAULT_(EFBIG);
    uint64_t end = start + length;

    if (mode == (FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE))
    {
        errno_t ret = vfs_punch_hole(handle->node, start, length);
        if (ret < 0) return SYSCALL_FAULT_(-ret);
        return ret == VFS_STATUS_SUCCESS ? 0 : SYSCALL_FAULT_(EOPNOTSUPP);
    }
    if (mode != 0) return SYSCALL_FAULT_(EOPNOTSUPP);

    if (end <= handle->node->size) return 0;

    uint64_t old_size = handle->node->size;
    anonfs_memfd_t *memfd = sys_fd_memfd(handle);
    if (memfd != NULL && sys_memfd_resize_sealed(memfd, end, &old_size)) return SYSCALL_FAULT_(EPERM);

    if (vfs_resize(handle->node, end) != VFS_STATUS_SUCCESS) return SYSCALL_FAULT_(EIO);
    return 0;
}

sys_(fsync, int fd)
{
    if (fd < 0) return SYSCALL_FAULT_(EBADF);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL || handle->node == NULL) return SYSCALL_FAULT_(EBADF);
    vfs_update(handle->node);
    return 0;
}

sys_(fdatasync, int fd)
{
    return sys_fsync(fd, 0, 0, 0, 0, 0, regs);
}

sys_(fadvise64, int fd, uint64_t offset, uint64_t len, int advice)
{
    (void)offset;
    (void)len;

    if (fd < 0) return SYSCALL_FAULT_(EBADF);
    if (advice < 0 || advice > 5) return SYSCALL_FAULT_(EINVAL);

    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL || handle->node == NULL) return SYSCALL_FAULT_(EBADF);
    return 0;
}

sys_(sync_file_range, int fd, int64_t offset, int64_t nbytes, uint64_t flags)
{
    (void)offset;
    (void)nbytes;
    (void)flags;
    return sys_fsync(fd, 0, 0, 0, 0, 0, regs);
}

sys_(sync)
{
    if (rootdir != NULL) vfs_update(rootdir);
    return 0;
}

sys_(getrandom, void *buf, size_t buflen, uint64_t flags)
{
    (void)flags;
    if (buf == NULL) return SYSCALL_FAULT_(EINVAL);
    if (buflen == 0) return 0;
    if (!user_range_mapped(current_user_pagedir(), buf, buflen)) return SYSCALL_FAULT_(EFAULT);

    size_t bounce_len = MIN(buflen, USER_IO_BOUNCE_BYTES);
    uint8_t *bounce = (uint8_t *)malloc(bounce_len);
    if (bounce == NULL) return SYSCALL_FAULT_(ENOMEM);

    tm tm;
    time_read(&tm);
    uint64_t seed = nanoTime() ^ ((uint64_t)mktime(&tm) << 32);
    tcb_t task = get_current_task();
    if (task != NULL)
    {
        seed ^= (uint64_t)task->tid;
        if (task->parent_group != NULL) seed ^= ((uint64_t)task->parent_group->pid << 16);
    }

    size_t written = 0;
    while (written < buflen)
    {
        size_t chunk = MIN(buflen - written, bounce_len);
        for (size_t i = 0; i < chunk; i++)
        {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            bounce[i] = (uint8_t)(seed & 0xffU);
        }
        if (!copy_to_user_pagedir(current_user_pagedir(), (uint8_t *)buf + written, bounce, chunk))
        {
            free(bounce);
            return written > 0 ? written : SYSCALL_FAULT_(EFAULT);
        }
        written += chunk;
    }

    free(bounce);
    return written;
}


sys_(getuid)
{
    tcb_t task = get_current_task();
    return task != NULL && task->parent_group != NULL ? task->parent_group->uid : 0;
}

sys_(getgid)
{
    tcb_t task = get_current_task();
    return task != NULL && task->parent_group != NULL ? task->parent_group->gid : 0;
}

sys_(setuid, uint32_t uid)
{
    if (uid == UINT32_MAX) return SYSCALL_FAULT_(EINVAL);
    tcb_t task = get_current_task();
    pcb_t process = task != NULL ? task->parent_group : NULL;
    if (process == NULL) return SYSCALL_FAULT_(ESRCH);

    if (process->euid == 0) {
        process->uid = process->euid = process->suid = process->fsuid = uid;
        return 0;
    }
    if (uid == process->uid || uid == process->suid) {
        process->euid = process->fsuid = uid;
        return 0;
    }
    return SYSCALL_FAULT_(EPERM);
}

sys_(setgid, uint32_t gid)
{
    if (gid == UINT32_MAX) return SYSCALL_FAULT_(EINVAL);
    tcb_t task = get_current_task();
    pcb_t process = task != NULL ? task->parent_group : NULL;
    if (process == NULL) return SYSCALL_FAULT_(ESRCH);

    if (process->euid == 0) {
        process->gid = process->egid = process->sgid = process->fsgid = gid;
        return 0;
    }
    if (gid == process->gid || gid == process->sgid) {
        process->egid = process->fsgid = gid;
        return 0;
    }
    return SYSCALL_FAULT_(EPERM);
}

sys_(setreuid, uint32_t ruid, uint32_t euid)
{
    return sys_setresuid(ruid, euid, (uint32_t)-1, 0, 0, 0, regs);
}

sys_(setregid, uint32_t rgid, uint32_t egid)
{
    return sys_setresgid(rgid, egid, (uint32_t)-1, 0, 0, 0, regs);
}

static bool linux_id_arg_allowed(uint32_t id, uint32_t real, uint32_t effective, uint32_t saved,
                                 bool privileged)
{
    return id == UINT32_MAX || privileged || id == real || id == effective || id == saved;
}

sys_(setresuid, uint32_t ruid, uint32_t euid, uint32_t suid)
{
    tcb_t task = get_current_task();
    pcb_t process = task != NULL ? task->parent_group : NULL;
    if (process == NULL) return SYSCALL_FAULT_(ESRCH);

    bool privileged = process->euid == 0;
    if (!linux_id_arg_allowed(ruid, process->uid, process->euid, process->suid, privileged) ||
        !linux_id_arg_allowed(euid, process->uid, process->euid, process->suid, privileged) ||
        !linux_id_arg_allowed(suid, process->uid, process->euid, process->suid, privileged))
        return SYSCALL_FAULT_(EPERM);

    if (ruid != UINT32_MAX) process->uid = ruid;
    if (euid != UINT32_MAX) process->euid = process->fsuid = euid;
    if (suid != UINT32_MAX) process->suid = suid;
    return 0;
}

sys_(getresuid, uint32_t *ruid, uint32_t *euid, uint32_t *suid)
{
    tcb_t task = get_current_task();
    pcb_t process = task != NULL ? task->parent_group : NULL;
    if (process == NULL) return SYSCALL_FAULT_(ESRCH);
    page_directory_t *pagedir = current_user_pagedir();
    if (ruid != NULL && !copy_to_user_pagedir(pagedir, ruid, &process->uid, sizeof(process->uid)))
        return SYSCALL_FAULT_(EFAULT);
    if (euid != NULL && !copy_to_user_pagedir(pagedir, euid, &process->euid, sizeof(process->euid)))
        return SYSCALL_FAULT_(EFAULT);
    if (suid != NULL && !copy_to_user_pagedir(pagedir, suid, &process->suid, sizeof(process->suid)))
        return SYSCALL_FAULT_(EFAULT);
    return 0;
}

sys_(setresgid, uint32_t rgid, uint32_t egid, uint32_t sgid)
{
    tcb_t task = get_current_task();
    pcb_t process = task != NULL ? task->parent_group : NULL;
    if (process == NULL) return SYSCALL_FAULT_(ESRCH);

    bool privileged = process->euid == 0;
    if (!linux_id_arg_allowed(rgid, process->gid, process->egid, process->sgid, privileged) ||
        !linux_id_arg_allowed(egid, process->gid, process->egid, process->sgid, privileged) ||
        !linux_id_arg_allowed(sgid, process->gid, process->egid, process->sgid, privileged))
        return SYSCALL_FAULT_(EPERM);

    if (rgid != UINT32_MAX) process->gid = rgid;
    if (egid != UINT32_MAX) process->egid = process->fsgid = egid;
    if (sgid != UINT32_MAX) process->sgid = sgid;
    return 0;
}

sys_(getresgid, uint32_t *rgid, uint32_t *egid, uint32_t *sgid)
{
    tcb_t task = get_current_task();
    pcb_t process = task != NULL ? task->parent_group : NULL;
    if (process == NULL) return SYSCALL_FAULT_(ESRCH);
    page_directory_t *pagedir = current_user_pagedir();
    if (rgid != NULL && !copy_to_user_pagedir(pagedir, rgid, &process->gid, sizeof(process->gid)))
        return SYSCALL_FAULT_(EFAULT);
    if (egid != NULL && !copy_to_user_pagedir(pagedir, egid, &process->egid, sizeof(process->egid)))
        return SYSCALL_FAULT_(EFAULT);
    if (sgid != NULL && !copy_to_user_pagedir(pagedir, sgid, &process->sgid, sizeof(process->sgid)))
        return SYSCALL_FAULT_(EFAULT);
    return 0;
}

sys_(setfsuid, uint32_t uid)
{
    tcb_t task = get_current_task();
    pcb_t process = task != NULL ? task->parent_group : NULL;
    if (process == NULL) return 0;
    uint32_t old_uid = process->fsuid;
    if (uid == process->fsuid ||
        linux_id_arg_allowed(uid, process->uid, process->euid, process->suid, process->euid == 0))
        process->fsuid = uid;
    return old_uid;
}

sys_(setfsgid, uint32_t gid)
{
    tcb_t task = get_current_task();
    pcb_t process = task != NULL ? task->parent_group : NULL;
    if (process == NULL) return 0;
    uint32_t old_gid = process->fsgid;
    if (gid == process->fsgid ||
        linux_id_arg_allowed(gid, process->gid, process->egid, process->sgid, process->euid == 0))
        process->fsgid = gid;
    return old_gid;
}

sys_(geteuid)
{
    return current_uid();
}

sys_(getegid)
{
    return current_gid();
}

#define LINUX_CAPABILITY_VERSION_1 0x19980330U
#define LINUX_CAPABILITY_VERSION_2 0x20071026U
#define LINUX_CAPABILITY_VERSION_3 0x20080522U

static int linux_capability_u32s(uint32_t version)
{
    switch (version)
    {
    case LINUX_CAPABILITY_VERSION_1: return 1;
    case LINUX_CAPABILITY_VERSION_2:
    case LINUX_CAPABILITY_VERSION_3: return 2;
    default: return 0;
    }
}

sys_(capget, struct user_cap_header *header, struct user_cap_data *data)
{
    if (header == NULL) return SYSCALL_FAULT_(EINVAL);

    struct user_cap_header kheader;
    if (!copy_from_user_pagedir(current_user_pagedir(), &kheader, header, sizeof(kheader)))
        return SYSCALL_FAULT_(EFAULT);

    int u32s = linux_capability_u32s(kheader.version);
    if (u32s == 0)
    {
        kheader.version = LINUX_CAPABILITY_VERSION_3;
        if (!copy_to_user_pagedir(current_user_pagedir(), header, &kheader, sizeof(kheader)))
            return SYSCALL_FAULT_(EFAULT);
        return SYSCALL_FAULT_(EINVAL);
    }
    if (kheader.pid < 0) return SYSCALL_FAULT_(EINVAL);
    if (kheader.pid > 0)
    {
        pcb_t process = found_pcb(kheader.pid);
        if (process == NULL || process->status == DEATH) return SYSCALL_FAULT_(ESRCH);
    }
    if (data == NULL) return 0;

    struct user_cap_data kdata[2];
    memset(kdata, 0, sizeof(kdata));
    if (current_uid() == 0)
    {
        kdata[0].effective = 0xffffffffU;
        kdata[0].permitted = 0xffffffffU;
        if (u32s > 1)
        {
            kdata[1].effective = 0x000001ffU;
            kdata[1].permitted = 0x000001ffU;
        }
    }

    if (!copy_to_user_pagedir(current_user_pagedir(), data, kdata, sizeof(struct user_cap_data) * (size_t)u32s))
        return SYSCALL_FAULT_(EFAULT);
    return 0;
}

sys_(capset, struct user_cap_header *header, struct user_cap_data *data)
{
    if (header == NULL || data == NULL) return SYSCALL_FAULT_(EINVAL);

    struct user_cap_header kheader;
    if (!copy_from_user_pagedir(current_user_pagedir(), &kheader, header, sizeof(kheader)))
        return SYSCALL_FAULT_(EFAULT);
    if (linux_capability_u32s(kheader.version) == 0) return SYSCALL_FAULT_(EINVAL);
    if (kheader.pid < 0) return SYSCALL_FAULT_(EINVAL);
    if (kheader.pid > 0)
    {
        pcb_t process = found_pcb(kheader.pid);
        if (process == NULL || process->status == DEATH) return SYSCALL_FAULT_(ESRCH);
    }
    return current_uid() == 0 ? 0 : SYSCALL_FAULT_(EPERM);
}

sys_(sysinfo, struct sysinfo *info)
{
    if (info == NULL) return SYSCALL_FAULT_(EINVAL);

    struct sysinfo kinfo;
    memset(&kinfo, 0, sizeof(kinfo));
    kinfo.uptime   = (int64_t)(bootNanoTime() / 1000000000ULL);
    kinfo.totalram = frame_allocator.origin_frames * PAGE_SIZE;
    kinfo.freeram  = frame_allocator.usable_frames * PAGE_SIZE;
    kinfo.procs    = pcb_group_queue != NULL && pcb_group_queue->size > UINT16_MAX ? UINT16_MAX :
                     pcb_group_queue != NULL                                      ? (uint16_t)pcb_group_queue->size
                                                                                  : 0;
    kinfo.mem_unit = 1;

    if (!copy_to_user_pagedir(current_user_pagedir(), info, &kinfo, sizeof(kinfo)))
        return SYSCALL_FAULT_(EFAULT);
    return 0;
}

sys_(chmod, char *path, uint64_t mode)
{
    if (path == NULL) return SYSCALL_FAULT_(EINVAL);
    char *resolved = NULL;
    int path_ret = resolve_user_path_at(AT_FDCWD, path, &resolved);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);

    vfs_node_t node = vfs_open(resolved);
    if (busybox_debug_current_linux_abi())
    {
        write_serial_fmt("[busybox-debug] chmod path=%s mode=0%llo open=%s\n",
                         resolved,
                         (unsigned long long)(mode & 07777),
                         node != NULL ? "hit" : "miss");
    }
    free(resolved);
    if (node == NULL) return SYSCALL_FAULT_(ENOENT);

    node->mode = (uint16_t)((node->mode & ~07777) | (mode & 07777));
    vfs_close(node);
    return 0;
}

sys_(fchmod, int fd, uint64_t mode)
{
    if (fd < 0) return SYSCALL_FAULT_(EBADF);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL || handle->node == NULL) return SYSCALL_FAULT_(EBADF);
    handle->node->mode = (uint16_t)((handle->node->mode & ~07777) | (mode & 07777));
    if (fd_shm_trace_enabled(handle))
    {
        char *path = vfs_get_fullpath(handle->node);
        write_serial_fmt("[shm-trace] fchmod task=%s fd=%d path=%s mode=0%llo ret=0 node=%p type=0x%x fsid=%u handle=%p\n",
                         trace_task_name(),
                         fd,
                         path != NULL ? path : "(null)",
                         (unsigned long long)(mode & 07777),
                         handle->node,
                         handle->node->type,
                         handle->node->fsid,
                         handle->node->handle);
        free(path);
    }
    return 0;
}

static void apply_node_owner(vfs_node_t node, uint32_t owner, uint32_t group)
{
    if (node == NULL) return;
    if (owner != UINT32_MAX) node->owner = owner;
    if (group != UINT32_MAX) node->group = group;
}

sys_(chown, char *path, uint32_t owner, uint32_t group)
{
    return sys_fchownat(AT_FDCWD, path, owner, group, 0, 0, regs);
}

sys_(fchown, int fd, uint32_t owner, uint32_t group)
{
    if (fd < 0) return SYSCALL_FAULT_(EBADF);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL || handle->node == NULL) return SYSCALL_FAULT_(EBADF);
    apply_node_owner(handle->node, owner, group);
    return 0;
}

sys_(fchownat, int dirfd, char *pathname, uint32_t owner, uint32_t group, int flags)
{
    if ((flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) != 0) return SYSCALL_FAULT_(EINVAL);
    if (pathname == NULL) return SYSCALL_FAULT_(EINVAL);
    char *resolved = NULL;
    int path_ret = resolve_user_path_at(dirfd, pathname, &resolved);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);

    vfs_node_t node = (flags & AT_SYMLINK_NOFOLLOW) ? vfs_open_no_follow(resolved) : vfs_open(resolved);
    free(resolved);
    if (node == NULL) return SYSCALL_FAULT_(ENOENT);

    apply_node_owner(node, owner, group);
    vfs_close(node);
    return 0;
}

sys_(fchmodat, int dirfd, char *pathname, uint64_t mode, int flags)
{
    (void)flags;
    if (pathname == NULL) return SYSCALL_FAULT_(EINVAL);
    char *resolved = NULL;
    int path_ret = resolve_user_path_at(dirfd, pathname, &resolved);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);

    vfs_node_t node = vfs_open(resolved);
    if (busybox_debug_current_linux_abi())
    {
        write_serial_fmt("[busybox-debug] fchmodat dirfd=%d path=%s mode=0%llo flags=0x%x open=%s\n",
                         dirfd,
                         resolved,
                         (unsigned long long)(mode & 07777),
                         flags,
                         node != NULL ? "hit" : "miss");
    }
    free(resolved);
    if (node == NULL) return SYSCALL_FAULT_(ENOENT);

    node->mode = (uint16_t)((node->mode & ~07777) | (mode & 07777));
    vfs_close(node);
    return 0;
}

sys_(utimensat, int dirfd, char *pathname, const struct timespec *times, int flags)
{
    if ((flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) != 0) return SYSCALL_FAULT_(EINVAL);
    if (times != NULL && !user_range_mapped(current_user_pagedir(), times, sizeof(struct timespec) * 2))
        return SYSCALL_FAULT_(EFAULT);

    char *kpath = NULL;
    bool target_fd = pathname == NULL;
    if (pathname != NULL)
    {
        int copy_ret = copy_string_from_user(&kpath, pathname, USER_PATH_MAX);
        if (copy_ret < 0) return SYSCALL_FAULT_((int)-copy_ret);
        target_fd = (flags & AT_EMPTY_PATH) && kpath[0] == '\0';
    }

    char *resolved = NULL;
    vfs_node_t node = NULL;
    bool close_node = true;
    if (target_fd)
    {
        if (dirfd == AT_FDCWD)
        {
            free(kpath);
            return SYSCALL_FAULT_(EINVAL);
        }
        fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, dirfd);
        if (handle == NULL || handle->node == NULL)
        {
            free(kpath);
            return SYSCALL_FAULT_(EBADF);
        }
        node = handle->node;
        close_node = false;
    }
    else
    {
        resolved = at_resolve_pathname(dirfd, kpath);
        free(kpath);
        kpath = NULL;
        if (resolved == NULL) return SYSCALL_FAULT_(ENOENT);
        node = (flags & AT_SYMLINK_NOFOLLOW) ? vfs_open_no_follow(resolved) : vfs_open(resolved);
        free(resolved);
    }
    if (node == NULL) return SYSCALL_FAULT_(ENOENT);

    uint64_t now = realtime_ns();
    if (times == NULL)
    {
        node->readtime = now;
        node->writetime = now;
    }
    else
    {
        struct timespec ktimes[2];
        if (!copy_from_user_pagedir(current_user_pagedir(), ktimes, times, sizeof(ktimes)))
        {
            if (close_node) vfs_close(node);
            return SYSCALL_FAULT_(EFAULT);
        }
        for (int i = 0; i < 2; i++)
        {
            if (ktimes[i].tv_nsec != UTIME_NOW && ktimes[i].tv_nsec != UTIME_OMIT &&
                (ktimes[i].tv_nsec < 0 || ktimes[i].tv_nsec >= 1000000000L))
            {
                if (close_node) vfs_close(node);
                return SYSCALL_FAULT_(EINVAL);
            }
        }

        if (ktimes[0].tv_nsec == UTIME_NOW) node->readtime = now;
        else if (ktimes[0].tv_nsec != UTIME_OMIT)
        {
            if (ktimes[0].tv_sec < 0 ||
                (uint64_t)ktimes[0].tv_sec > (UINT64_MAX - (uint64_t)ktimes[0].tv_nsec) / 1000000000ULL)
            {
                if (close_node) vfs_close(node);
                return SYSCALL_FAULT_(EINVAL);
            }
            node->readtime = (uint64_t)ktimes[0].tv_sec * 1000000000ULL + (uint64_t)ktimes[0].tv_nsec;
        }

        if (ktimes[1].tv_nsec == UTIME_NOW) node->writetime = now;
        else if (ktimes[1].tv_nsec != UTIME_OMIT)
        {
            if (ktimes[1].tv_sec < 0 ||
                (uint64_t)ktimes[1].tv_sec > (UINT64_MAX - (uint64_t)ktimes[1].tv_nsec) / 1000000000ULL)
            {
                if (close_node) vfs_close(node);
                return SYSCALL_FAULT_(EINVAL);
            }
            node->writetime = (uint64_t)ktimes[1].tv_sec * 1000000000ULL + (uint64_t)ktimes[1].tv_nsec;
        }
    }

    if (close_node) vfs_close(node);
    return 0;
}

sys_(utimes, char *filename, const struct timeval *times)
{
    if (filename == NULL) return SYSCALL_FAULT_(EINVAL);
    if (times != NULL && !user_range_mapped(current_user_pagedir(), times, sizeof(struct timeval) * 2))
        return SYSCALL_FAULT_(EFAULT);

    char *resolved = NULL;
    int path_ret = resolve_user_path_at(AT_FDCWD, filename, &resolved);
    if (path_ret < 0) return SYSCALL_FAULT_((int)-path_ret);

    vfs_node_t node = vfs_open(resolved);
    free(resolved);
    if (node == NULL) return SYSCALL_FAULT_(ENOENT);

    if (times != NULL)
    {
        struct timeval ktv[2];
        if (!copy_from_user_pagedir(current_user_pagedir(), ktv, times, sizeof(ktv)))
        {
            vfs_close(node);
            return SYSCALL_FAULT_(EFAULT);
        }
        for (int i = 0; i < 2; i++)
        {
            if (ktv[i].tv_sec < 0 || ktv[i].tv_usec < 0 || ktv[i].tv_usec >= 1000000L)
            {
                vfs_close(node);
                return SYSCALL_FAULT_(EINVAL);
            }
        }
        node->readtime = (uint64_t)ktv[0].tv_sec * 1000000000ULL + (uint64_t)ktv[0].tv_usec * 1000ULL;
        node->writetime = (uint64_t)ktv[1].tv_sec * 1000000000ULL + (uint64_t)ktv[1].tv_usec * 1000ULL;
    }
    else
    {
        uint64_t now = realtime_ns();
        node->readtime = now;
        node->writetime = now;
    }

    vfs_close(node);
    return 0;
}

sys_(fsopen, char *fsname, uint32_t flags)
{

    vfs_filesystem_t filesystem = NULL;
    vfs_filesystem_t pos, n;
    llist_for_each(pos, n, &fs_metadata_list, node)
    {
        if (strcmp(pos->name, fsname) != 0)
        {
            filesystem = pos;
            break;
        }
    }

    if (filesystem == NULL) return SYSCALL_FAULT_(ENOENT);

    vfs_node_t node = vfs_node_alloc(NULL, NULL);
    node->type      = file_none;
    node->handle    = filesystem;
    node->size = 0;

    fd_file_handle *handle =  (fd_file_handle*)calloc(1, sizeof(fd_file_handle));
    handle->node           = node;
    handle->fd             = queue_enqueue_lowest(get_current_task()->parent_group->file_open, handle);
    handle->flags          = flags;
    return handle->fd;
}

sys_(getppid)
{
    return get_current_task()->parent_group->parent_task->pid;
}

sys_(pidfd_open, int pid, uint32_t flags)
{
    (void)pid;
    (void)flags;
    return SYSCALL_FAULT_(ENOSYS);
}

sys_(mincore, uint64_t addr, uint64_t size, uint64_t vec)
{
    if (size == 0) { return 0; }

    if ((addr & (PAGE_SIZE - 1)) != 0) return SYSCALL_FAULT_(EINVAL);

    uint64_t aligned_size = 0;
    if (!align_up_u64(size, PAGE_SIZE, &aligned_size)) return SYSCALL_FAULT_(ENOMEM);
    if (check_user_overflow(addr, aligned_size)) return SYSCALL_FAULT_(ENOMEM);

    uint64_t num_pages = aligned_size / PAGE_SIZE;
    if (vec == 0 || check_user_overflow(vec, num_pages)) return SYSCALL_FAULT_(EFAULT);

    tcb_t task = get_current_task();
    pcb_t process = task != NULL ? task->parent_group : NULL;
    if (process == NULL || process->pagedir == NULL) return SYSCALL_FAULT_(EFAULT);

    uint8_t *kvec = (uint8_t *)malloc((size_t)num_pages);
    if (kvec == NULL) return SYSCALL_FAULT_(ENOMEM);

    mm_op_lock_acquire();
    for (uint64_t i = 0; i < num_pages; i++)
    {
        uint64_t page = addr + i * PAGE_SIZE;
        uint64_t flags = 0;
        bool present = page_table_get_flags(process->pagedir, page, &flags) &&
                       ((flags & (PTE_PRESENT | PTE_USER)) == (PTE_PRESENT | PTE_USER));
        if (vma_find(&process->vma_manager, page) == NULL && !present)
        {
            mm_op_lock_release();
            free(kvec);
            return SYSCALL_FAULT_(ENOMEM);
        }

        kvec[i] = present ? 1 : 0;
    }
    mm_op_lock_release();

    bool copied = copy_to_user_pagedir(process->pagedir, (void *)vec, kvec, (size_t)num_pages);
    free(kvec);
    if (!copied) return SYSCALL_FAULT_(EFAULT);
    return 0;
}

sys_(pivot_root, char *new_root, char *put_old)
{
    //TODO 未经测试和验证的实现
    vfs_node_t nroot = vfs_open(new_root);
    vfs_node_t src_root;
    if (nroot == NULL) return SYSCALL_FAULT_(ENOENT);
    vfs_node_t oroot;
    if (!nroot->is_mount)
    {
        vfs_close(nroot);
        goto error_pr;
    }
    oroot = vfs_open(put_old);
    if (oroot == NULL) return SYSCALL_FAULT_(ENOENT);
    if (!(oroot->type & file_dir)) goto error_pr;
    if (list_length(oroot->child) > 0) goto error_pr;
    if (oroot->root != nroot) goto error_pr;
    src_root = get_rootdir();
    set_rootdir(nroot);
    oroot->handle = src_root->handle;
    oroot->child  = src_root->child;
    return 0;
error_pr:
    return SYSCALL_FAULT_(EINVAL);
}


sys_(statfs, char *path, struct statfs *buf)
{
    if (path == NULL || buf == NULL) return SYSCALL_FAULT_(EINVAL);

    char *kpath = NULL;
    int ret = copy_string_from_user(&kpath, path, USER_PATH_MAX);
    if (ret < 0) return SYSCALL_FAULT_((int)-ret);

    vfs_node_t node = vfs_open(kpath);
    free(kpath);
    if (node == NULL) return SYSCALL_FAULT_(ENOENT);
    uint64_t status = statfs_kernel_node(node, buf);
    vfs_close(node);
    return status;
}

sys_(fstatfs, int fd, struct statfs *buf)
{
    if (fd < 0 || buf == NULL) return SYSCALL_FAULT_(EINVAL);
    fd_file_handle *handle = (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, fd);
    if (handle == NULL || handle->node == NULL) return SYSCALL_FAULT_(EBADF);
    return statfs_kernel_node(handle->node, buf);
}

sys_(eventfd, uint64_t initial_value)
{
    int ret = anonfs_create_eventfd(initial_value, 0);
    fd_file_handle *handle =
        ret >= 0 ? (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, (size_t)ret) : NULL;
    trace_udev_fd_result("eventfd", ret, handle, initial_value, 0, ret);
    return ret < 0 ? SYSCALL_FAULT_(-ret) : (uint64_t)ret;
}

sys_(eventfd2, uint64_t initial_value, uint64_t flags)
{
    int ret = anonfs_create_eventfd(initial_value, (uint32_t)flags);
    fd_file_handle *handle =
        ret >= 0 ? (fd_file_handle *)queue_get(get_current_task()->parent_group->file_open, (size_t)ret) : NULL;
    trace_udev_fd_result("eventfd2", ret, handle, initial_value, flags, ret);
    return ret < 0 ? SYSCALL_FAULT_(-ret) : (uint64_t)ret;
}

sys_(inotify_init)
{
    int ret = anonfs_create_inotify(0);
    if (trace_udev_task()) write_serial_fmt("[udev-trace] sys:inotify_init task=%s ret=%d\n",
                                            get_current_task() != NULL ? get_current_task()->name : "(null)",
                                            ret);
    return ret < 0 ? SYSCALL_FAULT_(-ret) : (uint64_t)ret;
}

sys_(inotify_init1, int flags)
{
    int ret = anonfs_create_inotify((uint32_t)flags);
    if (trace_udev_task()) write_serial_fmt("[udev-trace] sys:inotify_init1 task=%s flags=0x%x ret=%d\n",
                                            get_current_task() != NULL ? get_current_task()->name : "(null)",
                                            flags,
                                            ret);
    return ret < 0 ? SYSCALL_FAULT_(-ret) : (uint64_t)ret;
}

sys_(inotify_add_watch, int fd, const char *pathname, uint32_t mask)
{
    int ret = anonfs_inotify_add_watch(fd, pathname, mask);
    if (trace_udev_task()) write_serial_fmt("[udev-trace] sys:inotify_add_watch task=%s fd=%d mask=0x%x ret=%d\n",
                                            get_current_task() != NULL ? get_current_task()->name : "(null)",
                                            fd,
                                            mask,
                                            ret);
    return ret < 0 ? SYSCALL_FAULT_(-ret) : (uint64_t)ret;
}

sys_(inotify_rm_watch, int fd, int wd)
{
    int ret = anonfs_inotify_rm_watch(fd, wd);
    if (trace_udev_task()) write_serial_fmt("[udev-trace] sys:inotify_rm_watch task=%s fd=%d wd=%d ret=%d\n",
                                            get_current_task() != NULL ? get_current_task()->name : "(null)",
                                            fd,
                                            wd,
                                            ret);
    return ret < 0 ? SYSCALL_FAULT_(-ret) : (uint64_t)ret;
}

sys_(signalfd, int ufd, sigset_t *mask, size_t sizemask)
{
    int ret = anonfs_create_signalfd(ufd, mask, sizemask, 0);
    return ret < 0 ? SYSCALL_FAULT_(-ret) : (uint64_t)ret;
}

sys_(signalfd4, int ufd, sigset_t *mask, size_t sizemask, uint64_t flags)
{
    int ret = anonfs_create_signalfd(ufd, mask, sizemask, (uint32_t)flags);
    return ret < 0 ? SYSCALL_FAULT_(-ret) : (uint64_t)ret;
}

sys_(timerfd_create, int clockid, int flags)
{
    int ret = anonfs_create_timerfd(clockid, (uint32_t)flags);
    return ret < 0 ? SYSCALL_FAULT_(-ret) : (uint64_t)ret;
}

sys_(timerfd_settime, int fd, int flags, const struct itimerspec *new_value, struct itimerspec *old_value)
{
    int ret = anonfs_timerfd_settime(fd, flags, new_value, old_value);
    return ret < 0 ? SYSCALL_FAULT_(-ret) : (uint64_t)ret;
}

sys_(memfd_create, const char *name, uint64_t flags)
{
    int ret = anonfs_create_memfd(name, (uint32_t)flags);
    if (task_shm_trace_enabled())
    {
        write_serial_fmt("[shm-trace] memfd_create task=%s flags=0x%llx ret=%d\n",
                         trace_task_name(),
                         (unsigned long long)flags,
                         ret);
    }
    return ret < 0 ? SYSCALL_FAULT_(-ret) : (uint64_t)ret;
}


sys_(sendfile, int out_fd, int in_fd, uint64_t *offset_ptr, size_t count)
{
    pcb_t           process    = get_current_task()->parent_group;
    fd_file_handle *out_handle =  (fd_file_handle*)queue_get(process->file_open, out_fd);
    fd_file_handle *in_handle  =  (fd_file_handle*)queue_get(process->file_open, in_fd);
    if (out_handle == NULL || in_handle == NULL || out_handle->node == NULL || in_handle->node == NULL)
        return SYSCALL_FAULT_(EBADF);

    page_directory_t *pagedir = process->pagedir;
    uint64_t current_offset = in_handle->offset;
    if (offset_ptr != NULL &&
        !copy_from_user_pagedir(pagedir, &current_offset, offset_ptr, sizeof(current_offset)))
        return SYSCALL_FAULT_(EFAULT);
    size_t   total_sent     = 0;

    size_t remaining = count;

    char *buffer = (char *)malloc(SENDFILE_BUF_SIZE);
    if (buffer == NULL) { return SYSCALL_FAULT_(ENOMEM); }

    while (remaining > 0)
    {
        size_t bytes_to_read = remaining < SENDFILE_BUF_SIZE ? remaining : SENDFILE_BUF_SIZE;
        size_t bytes_read;
        size_t bytes_written;
        bytes_read = vfs_read(in_handle->node, buffer, current_offset, bytes_to_read);
        int64_t read_status = vfs_io_status(bytes_read);
        if (read_status < 0)
        {
            if (total_sent == 0) { free(buffer); return SYSCALL_FAULT_(EIO); }
            break;
        }
        bytes_read = (size_t)read_status;
        if (bytes_read == 0) break;
        if (bytes_read > bytes_to_read)
        {
            free(buffer);
            return total_sent > 0 ? total_sent : SYSCALL_FAULT_(EIO);
        }
        bytes_written = vfs_write(out_handle->node, buffer, out_handle->offset, bytes_read);
        int64_t write_status = vfs_io_status(bytes_written);
        if (write_status < 0)
        {
            if (total_sent == 0) { free(buffer); return SYSCALL_FAULT_(EIO); }
            break;
        }
        bytes_written = (size_t)write_status;
        if (bytes_written == 0) break;
        if (bytes_written > bytes_read)
        {
            free(buffer);
            return total_sent > 0 ? total_sent : SYSCALL_FAULT_(EIO);
        }
        if (bytes_written < bytes_read) { bytes_read = bytes_written; }
        current_offset     += bytes_read;
        out_handle->offset += bytes_read;
        total_sent         += bytes_read;
        remaining          -= bytes_read;
    }
    free(buffer);
    if (offset_ptr != NULL)
    {
        if (!copy_to_user_pagedir(pagedir, offset_ptr, &current_offset, sizeof(current_offset)))
            return SYSCALL_FAULT_(EFAULT);
    }
    else
    {
        in_handle->offset = current_offset;
    }
    return total_sent;
}
