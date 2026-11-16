// SPDX-License-Identifier: Apache-2.0
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <initializer_list>
#include <mutex>
#include <new>
#include <sys/stat.h>
#include <sys/uio.h>
#include <thread>
#include <vector>
struct spin_t { std::mutex lock; };
#define SPIN_INIT {}
static thread_local unsigned locks;
static void spin_lock(spin_t *lock) { lock->lock.lock(); ++locks; }
static void spin_unlock(spin_t *lock) { assert(locks); --locks; lock->lock.unlock(); }
static std::atomic<int> allocation_fail{-1}, allocations{0};
static thread_local bool pause_allocation;
static std::atomic<bool> allocation_entered{false}, allocation_continue{false};
static void *checked_malloc(size_t bytes)
{
    assert(!locks);
    if (pause_allocation)
    {
        allocation_entered = true;
        while (!allocation_continue.load()) std::this_thread::yield();
        pause_allocation = false;
    }
    if (allocation_fail.load() >= 0 && allocation_fail.fetch_sub(1) == 0) return nullptr;
    void *result = std::malloc(bytes); if (result) ++allocations; return result;
}
static void checked_free(void *pointer)
{
    assert(!locks); if (pointer) --allocations; std::free(pointer);
}
static void *checked_calloc(size_t count,size_t size)
{
    assert(!size || count<=size_t(-1)/size);
    void *result=checked_malloc(count*size);if(result)memset(result,0,count*size);return result;
}
struct vfs_node { unsigned id, refs = 1; uint32_t type = 0; uint64_t size = 128; void *handle = nullptr; uint64_t flags = 0; };
using vfs_node_t = vfs_node *;
struct fd_file_handle { vfs_node_t node; size_t offset, fd; uint64_t flags; };
// Event counters have a separate production concurrency harness. These
// ordinary-file/pipe cases must never enter their specialized user copy.
static bool eventfd_is_node(vfs_node_t) { return false; }
static int64_t eventfd_read_user(fd_file_handle *, void *, size_t) { assert(false); return -EINVAL; }
struct lock_node { void *data; lock_node *next, *prev; size_t index; };
struct lock_queue { lock_node *head = nullptr, *tail = nullptr, *rr_cursor = nullptr; spin_t lock; size_t size = 0, next_index = 0; };
enum TaskStatus { RUNNING, DEATH, OUT, ZOMBIE, WAIT };
struct page_directory_t {};
struct process
{
    lock_queue *file_open;
    TaskStatus status = RUNNING;
    bool linux_abi = false;
    page_directory_t *pagedir = nullptr;
    size_t *file_open_shared_refs = nullptr;
    lock_queue *thread_queue = nullptr;
    uint32_t fd_cleanup_state = 0;
    struct task *wait_owner = nullptr;
    process *parent_task = nullptr;
    lock_queue *child_pcb = nullptr;
    size_t pid = 1, ppid = 0, child_index = 0;
    bool notify_pcor_registered = false;
    uint64_t notify_pcor_func = 0;
    int notify_pcor_pipe_write_fd = -1;
    int exit_code = 0;
    char name[8] = "process";
};
using pcb_t = process *;
struct task { pcb_t parent_group; TaskStatus status = RUNNING; size_t tid = 1; };
using tcb_t = task *;
// Native handle retirement is exercised separately by test_xnet.py.
static void xnet_process_release(pcb_t) { assert(!locks); }
static void xnet_thread_release(tcb_t) { assert(!locks); }
static thread_local tcb_t current;
static tcb_t get_current_task() { return current; }
static void scheduler_yield();
static fd_file_handle *fd_dup(fd_file_handle *source);
static lock_queue *queue_init();
static void queue_destroy(lock_queue *queue);
constexpr int file_socket = 0x10, file_pipe = 0x100, file_dir = 0x8;
constexpr int file_stream = 0x20, file_ptmx = 0x800, file_pts = 0x1000;
struct PROCESSOR_INFO { tcb_t current_task = nullptr; };
static PROCESSOR_INFO cpu;
[[maybe_unused]] static size_t get_cpu_num() { return 1; }
[[maybe_unused]] static PROCESSOR_INFO *get_cpu(size_t) { return &cpu; }
static bool scheduler_task_referenced(tcb_t task) { return cpu.current_task==task; }
static std::atomic<unsigned> block_abandons{0};
static void block_access_abandon_owner(const void *owner, uint64_t tid)
{
    auto *task = static_cast<const struct task *>(owner);
    assert(!locks && task && tid == task->tid && task->status == DEATH && !scheduler_task_referenced((tcb_t)task));
    ++block_abandons;
}
namespace installer
{
static std::atomic<unsigned> job_abandons{0};
static void jobs_abandon_worker(const void *owner, uint64_t tid)
{
    auto *task = static_cast<const struct task *>(owner);
    assert(!locks && task && tid == task->tid && task->status == DEATH &&
           !scheduler_task_referenced((tcb_t)task));
    ++job_abandons;
}
}
static bool process_has_preparation(pcb_t) { return false; }
static void abandon_process_preparations(tcb_t) {}
static bool scheduler_process_referenced(pcb_t process)
{ return cpu.current_task && cpu.current_task->parent_group==process; }
static unsigned closes[4096];
static int close_error;
static void (*close_hook)();
static std::atomic<bool> pause_close{false}, close_entered{false}, close_continue{false};
static int vfs_close(vfs_node_t node)
{
    assert(!locks && node->refs);
    if (pause_close.load())
    {
        close_entered = true;
        while (!close_continue.load()) std::this_thread::yield();
    }
    ++closes[node->id];
    if (close_hook) { auto hook = close_hook; close_hook = nullptr; hook(); }
    if (!--node->refs) delete node;
    return close_error;
}
static lock_queue processes;
lock_queue *pcb_group_queue = &processes;
#define malloc checked_malloc
#define calloc checked_calloc
#define free checked_free
#include "position_api.inc"
#include "position_production.inc"
#include "fd_api.inc"
#include "fd_production.inc"
#undef malloc
#undef calloc
#undef free
static fd_file_handle *handle(unsigned id, uint32_t kind = 0)
{
    auto *result = static_cast<fd_file_handle *>(checked_malloc(sizeof(fd_file_handle)));
    assert(result); *result = {new vfs_node{id, 1, kind},0,0,O_RDWR}; return result;
}
static void (*duplicate_hook)();
static fd_file_handle *fd_dup(fd_file_handle *source)
{
    if (duplicate_hook) { auto hook = duplicate_hook; duplicate_hook = nullptr; hook(); }
    auto *copy=static_cast<fd_file_handle *>(checked_malloc(sizeof(fd_file_handle)));
    if(copy)
    {
        *copy=*source;
        if(fd_position_share(source,copy)){checked_free(copy);return nullptr;}
        ++copy->node->refs;
    }
    return copy;
}
static lock_queue table;
static process process_state{&table};
static task owner{&process_state};
static process kernel_process{nullptr};
static pcb_t kernel_group=&kernel_process;
static lock_queue adopted_children;
static bool detach_process_child(pcb_t);
static bool actual_collection;
static bool kill_proc_deferred(pcb_t process,int)
{ assert(!locks && process->fd_cleanup_state==4);process->status=DEATH;return true; }
static unsigned collections;
static void collect_quiesced_process(pcb_t process)
{
    assert(!locks && process->fd_cleanup_state==3);++collections;
    if(actual_collection){assert(detach_process_child(process));delete process;}
}
static void ext4fs_quiescent_exit() { assert(!locks); }
static void fatfs_quiescent_exit() { assert(!locks); }
static std::vector<lock_queue *> owned_queues;
static lock_queue *queue_init()
{
    assert(!locks);
    auto *queue = new lock_queue;
    owned_queues.push_back(queue);
    return queue;
}
static void queue_destroy(lock_queue *queue)
{
    assert(!locks && !queue->head);
    queue->size = 0;
    for (auto it = owned_queues.begin(); it != owned_queues.end(); ++it)
        if (*it == queue) { owned_queues.erase(it); delete queue; break; }
}
#define free checked_free
#include "fd_cleanup.inc"
#undef free
static void drain()
{
    while (auto *entry = fd_detach_first(&table)) fd_retire_handle(entry);
    assert(!table.head && !table.size);
}
static int last_error;
static int vfs_last_error() { return last_error; }
constexpr int VFS_STATUS_SUCCESS = 0, VFS_STATUS_FAILED = -1;
constexpr size_t USER_IOV_MAX = 1024;
constexpr size_t SENDFILE_BUF_SIZE = 4096;
constexpr unsigned CLOSE_RANGE_UNSHARE=2,CLOSE_RANGE_CLOEXEC=4;
struct pipe_info_t { unsigned write_fds; };
struct pipe_specific_t { pipe_info_t *info; };
static bool checked_mul_size(size_t a,size_t b,size_t *out) { if (b && a > size_t(-1)/b) return false; *out=a*b;return true; }
static bool checked_add_size(size_t a,size_t b,size_t *out) { if(a>size_t(-1)-b)return false;*out=a+b;return true; }
static bool trace_stdio, serial_stalled;
static unsigned mirrored_writes;
static bool trace_xbps_task() { return trace_stdio; }
static void mirror_linux_output_to_serial(const char *,const void *,size_t)
{
    assert(!serial_stalled && "ordinary terminal IO waited for the diagnostic UART");
    ++mirrored_writes;
}
static void *current_user_pagedir() { return nullptr; }
static bool user_range_mapped(void *,const void *,size_t) { return true; }
static bool copy_from_user_pagedir(void *,void *out,const void *in,size_t bytes) { assert(!locks); memcpy(out,in,bytes);return true; }
static unsigned next_pipe=1100;
static int pipefs_create_pair(vfs_node_t *input,vfs_node_t *output)
{
    *input=new vfs_node{next_pipe++,1,file_pipe};*output=new vfs_node{next_pipe++,1,file_pipe};return 0;
}
static void *regs=reinterpret_cast<void *>(1);
static bool trace_xbps_wait_task() { return false; }
static void wait4_discard_exit_message(pcb_t,int) {}
static void write_serial_fmt(const char *,...) {}
static std::atomic<bool> pause_copy{false},copy_entered{false},copy_continue{false};
static bool copy_fault,reuse_on_copy;
static bool copy_to_user_pagedir(void *,void *out,const void *in,size_t bytes)
{
    assert(!locks);
    if(reuse_on_copy)
    {
        reuse_on_copy=false;
        int input_fd=static_cast<const int *>(in)[0];
        assert(!fd_retire_handle(fd_detach_descriptor(&process_state,size_t(input_fd))));
        assert(fd_install_handle(&process_state,handle(1200),input_fd,true)==input_fd);
    }
    if(pause_copy.load())
    {copy_entered=true;while(!copy_continue.load())std::this_thread::yield();}
    if(copy_fault)return false;memcpy(out,in,bytes);return true;
}
static void vfs_update(vfs_node_t) { assert(!locks); }
static void scheduler_yield() { std::this_thread::yield(); }
static bool close_in_io, close_both_in_io;
static std::vector<unsigned> observed;
static void observe(fd_file_handle *value)
{
    assert(!locks);
    if (close_in_io)
    {
        close_in_io = false;
        assert(!fd_retire_handle(fd_detach_descriptor(&process_state, 7)));
        assert(!closes[value->node->id]);
        assert(fd_install_handle(&process_state, handle(2000), 7, true) == 7);
        if(close_both_in_io)
        {
            close_both_in_io=false;
            assert(!fd_retire_handle(fd_detach_descriptor(&process_state,8)));
            assert(fd_install_handle(&process_state,handle(2001),8,true)==8);
        }
    }
    observed.push_back(value->node->id);
}
static int64_t read_to_user_buffer(fd_file_handle *value,void *out,size_t bytes,bool,size_t,bool advance)
{
    observe(value); if (bytes) memset(out,value->node->id,bytes); if (advance) value->offset += bytes; return int64_t(bytes);
}
static int64_t pipe_read_to_user_buffer(fd_file_handle *value,void *out,size_t bytes) { return read_to_user_buffer(value,out,bytes,false,0,true); }
static int64_t write_from_user_buffer(fd_file_handle *value,const void *,size_t bytes,bool)
{ observe(value);value->offset+=bytes;return int64_t(bytes); }
static void observe_node(vfs_node_t node)
{
    // A temporary fake handle only routes the simulated concurrent close.
    fd_file_handle temporary{node,0,7,0}; observe(&temporary);
}
static int vfs_resize(vfs_node_t node,uint64_t size) { observe_node(node);node->size=size;return 0; }
static size_t vfs_read(vfs_node_t node,void *out,size_t,size_t bytes)
{ observe_node(node);memset(out,node->id,bytes);return bytes; }
static size_t vfs_write(vfs_node_t node,void *,size_t,size_t bytes)
{ observe_node(node);return bytes; }
static bool ext4fs_owns_node(vfs_node_t) { return true; }
static int ext4fs_sync(vfs_node_t node) { observe_node(node);return 0; }
static uint64_t fill_stat_from_node(vfs_node_t node,struct stat *out) { observe_node(node); memset(out,0,sizeof(*out));return 0; }
static uint64_t copy_stat_to_user(struct stat *out,const struct stat *in) { memcpy(out,in,sizeof(*out));return 0; }
struct statfs { uint64_t blocks; };
static uint64_t statfs_kernel_node(vfs_node_t node,struct statfs *) { observe_node(node);return 0; }
#define queue_foreach(queue,node) for(lock_node *node=(queue)->head;node;node=node->next)
#define unlikely(x) (x)
#define SYSCALL_FAULT_(error) uint64_t(-int64_t(error))
#define sys_(name, ...) static uint64_t sys_##name(__VA_ARGS__)
#define malloc checked_malloc
#define calloc checked_calloc
#define free checked_free
#include "fd_handlers.inc"
#undef malloc
#undef calloc
#undef free
static void simple_lifetimes()
{
    for (uint32_t kind : {0U,0x100U,0x800U,0x1000U})
    {
        unsigned id = 10 + kind / 0x100;
        assert(fd_install_handle(&process_state,handle(id,kind),7,true)==7);
        FdOperation first,second;
        assert(!first.acquire(7) && !second.acquire(7));
        auto *original = first.get();
        assert(!fd_retire_handle(fd_detach_descriptor(&process_state,7)) && !closes[id]);
        assert(fd_install_handle(&process_state,handle(id+100),7,true)==7);
        assert(original->node->id==id && second.get()==original);
    }
    drain();
    unsigned before = closes[500];
    assert(fd_install_handle(&process_state,handle(500),7,true)==7);
    allocation_fail=0; int error; assert(!fd_operation_acquire(7,error) && error==-ENOMEM);
    allocation_fail=-1; assert(closes[500]==before);
    close_error=-EIO;
    assert(fd_retire_handle(fd_detach_descriptor(&process_state,7))==-EIO && closes[500]==before+1);
    close_error=0;
    assert(!fd_operation_acquire(99,error) && error==-EBADF);
}
static void abandoned_owner()
{
    assert(fd_install_handle(&process_state,handle(700),7,true)==7);
    int error; auto *record=fd_operation_acquire(7,error);assert(record && !error);
    assert(!fd_retire_handle(fd_detach_descriptor(&process_state,7)));
    owner.status=DEATH;cpu.current_task=&owner;
    assert(!fd_operation_thread_exit(&owner) && !closes[700]);
    fd_reap_abandoned_operations();assert(!closes[700]);
    cpu.current_task=nullptr;
    fd_reap_abandoned_operations();
    assert(fd_operation_thread_exit(&owner) && closes[700]==1);
    owner.status=RUNNING;
}
static void replacement_and_cloexec()
{
    assert(fd_install_handle(&process_state,handle(970),7,true)==7);
    {
        FdOperation old;assert(!old.acquire(7));
        assert(fd_install_handle(&process_state,handle(971),7,true)==7);
        assert(!closes[970] && old.get()->node->id==970);
        fd_mark_cloexec(&process_state,7,7);
        auto *closed=fd_detach_matching(&process_state,0,size_t(-1),true);
        assert(closed && (closed->flags&O_CLOEXEC) && !fd_retire_handle(closed));
    }
    assert(closes[970]==1 && closes[971]==1);
    assert(fd_install_handle(&process_state,handle(979),7,true)==7);
    close_hook=[] { assert(!fd_retire_handle(fd_detach_descriptor(&process_state,7))); };
    // Physical close of the replaced handle can close the freshly published
    // FD before install returns. The publisher must use its saved result only.
    assert(fd_install_handle(&process_state,handle(980),7,true)==7);
    assert(closes[979]==1 && closes[980]==1 && !table.head);
}
static void handlers()
{
    for (unsigned operation=0;operation<10;++operation)
    {
        unsigned id=1000+operation;
        assert(fd_install_handle(&process_state,handle(id),7,true)==7);
        observed.clear();close_in_io=true;
        uint8_t bytes[8]{};iovec vectors[]={{bytes,2},{bytes+2,2}};struct stat info;
        uint64_t result;
        switch(operation)
        {
        case 0:result=sys_read(7,bytes,4);break;
        case 1:result=sys_write(7,bytes,4);break;
        case 2:result=sys_pread(7,bytes,4,0);break;
        case 3:result=sys_pwrite(7,bytes,4,0);break;
        case 4:result=sys_readv(7,vectors,2);break;
        case 5:result=sys_writev(7,vectors,2);break;
        case 6:result=sys_ftruncate(7,4);break;
        case 7:result=sys_fsync(7);break;
        default:result=sys_fstat(7,&info);break;
        }
        assert(int64_t(result)>=0 && !observed.empty());
        for(unsigned seen:observed)assert(seen==id);
        assert(closes[id]==1);drain();
    }
}
static void concurrent_close()
{
    assert(fd_install_handle(&process_state,handle(800),7,true)==7);
    std::atomic<bool> entered{false},closed{false};
    std::thread operation([&]{current=&owner;FdOperation pin;assert(!pin.acquire(7));entered=true;
        while(!closed.load())assert(pin.get()->node->id==800);assert(pin.get()->node->id==800);});
    while(!entered.load())std::this_thread::yield();
    assert(!fd_retire_handle(fd_detach_descriptor(&process_state,7)) && !closes[800]);
    assert(fd_install_handle(&process_state,handle(801),7,true)==7);closed=true;operation.join();
    assert(closes[800]==1 && !closes[801]);drain();
}
static void table_detachment_before_pin()
{
    auto *temporary = new lock_queue;
    process_state.file_open = temporary;
    assert(fd_install_handle(&process_state,handle(900),7,true)==7);
    allocation_entered=false;allocation_continue=false;
    std::thread operation([&]{current=&owner;pause_allocation=true;FdOperation pin;assert(pin.acquire(7)==-EBADF);});
    while(!allocation_entered.load())std::this_thread::yield();
    assert(fd_detach_process_table(&process_state)==temporary);
    while(auto *value=fd_detach_first(temporary))fd_retire_handle(value);
    delete temporary;allocation_continue=true;operation.join();
    process_state.file_open=&table;
    assert(closes[900]==1);
}
static void quiescent_process_cleanup()
{
    lock_queue threads;
    lock_node thread_entry{&owner,nullptr,nullptr,0};threads.head=&thread_entry;
    process_state.thread_queue=&threads;
    lock_node process_entry{&process_state,nullptr,nullptr,0};processes.head=&process_entry;
    assert(fd_install_handle(&process_state,handle(950),7,true)==7);
    process_state.status=ZOMBIE;owner.status=DEATH;cpu.current_task=&owner;
    unsigned before_abandons = block_abandons;
    unsigned before_jobs = installer::job_abandons;
    reap_quiesced_file_descriptors();assert(process_state.file_open==&table && !closes[950]);
    assert(block_abandons == before_abandons);
    assert(installer::job_abandons == before_jobs);
    assert(claim_process_collection(&process_state)==2);
    assert(process_state.fd_cleanup_state==4 && claim_process_collection(&process_state)==0);
    process_state.fd_cleanup_state=0;
    cpu.current_task=nullptr;pause_close=true;close_entered=false;close_continue=false;
    std::thread reaper([]{reap_quiesced_file_descriptors();});
    while(!close_entered.load())std::this_thread::yield();
    assert(block_abandons == before_abandons + 1);
    assert(installer::job_abandons == before_jobs + 1);
    assert(process_state.fd_cleanup_state==1 && !claim_process_collection(&process_state));
    close_continue=true;reaper.join();pause_close=false;
    assert(process_state.fd_cleanup_state==3 && !process_state.file_open && closes[950]==1 && collections==1);
    assert(claim_process_collection(&process_state)==0);
    process_state.file_open=&table;process_state.fd_cleanup_state=0;
    reap_quiesced_file_descriptors();
    assert(process_state.fd_cleanup_state==2 && !process_state.file_open);
    assert(claim_process_collection(&process_state)==1 && process_state.fd_cleanup_state==3);
    process_state.file_open=&table;process_state.fd_cleanup_state=0;process_state.status=DEATH;
    reap_quiesced_file_descriptors();
    assert(process_state.fd_cleanup_state==3 && collections==2);
    process_state.file_open=&table;process_state.status=RUNNING;owner.status=RUNNING;
    process_state.fd_cleanup_state=0;process_state.thread_queue=nullptr;processes.head=nullptr;
}
static void pipe_creation_unwind()
{
    int fds[2];
    for(int failed=0;failed<6;++failed)
    {
        unsigned first=next_pipe;
        allocation_fail=failed;
        assert(int64_t(sys_pipe2(fds,0))==-ENOMEM);
        allocation_fail=-1;
        assert(!table.head && closes[first]==1 && closes[first+1]==1);
    }
    unsigned first=next_pipe;
    assert(!sys_pipe2(fds,O_CLOEXEC) && table.size==2);
    drain();assert(closes[first]==1 && closes[first+1]==1);
    first=next_pipe;copy_fault=true;reuse_on_copy=true;
    assert(int64_t(sys_pipe2(fds,0))==-EFAULT);
    copy_fault=false;
    assert(closes[first]==1 && closes[first+1]==1 && !closes[1200] && table.size==1);
    drain();assert(closes[1200]==1);
}
static void close_and_duplicate_handlers()
{
    assert(int64_t(sys_close(99))==-EBADF);
    assert(fd_install_handle(&process_state,handle(1300),7,true)==7);
    close_error=-EIO;assert(int64_t(sys_close(7))==-EIO);close_error=0;
    assert(closes[1300]==1);
    assert(fd_install_handle(&process_state,handle(1301),7,true)==7);
    assert(fd_install_handle(&process_state,handle(1302),8,true)==8);
    {
        FdOperation old;assert(!old.acquire(8));
        assert(sys_dup2(7,8)==8 && !closes[1302] && old.get()->node->id==1302);
        assert(sys_dup2(7,7)==7 && int64_t(sys_dup2(99,99))==-EBADF);
    }
    assert(closes[1302]==1);
    assert(sys_dup3(7,9,O_CLOEXEC)==9);
    {
        FdOperation created;assert(!created.acquire(9) && (created.get()->flags&O_CLOEXEC));
    }
    assert(sys_dup(7)==0);
    assert(!sys_close_range(7,9,CLOSE_RANGE_CLOEXEC));
    while(auto *value=fd_detach_matching(&process_state,0,size_t(-1),true))fd_retire_handle(value);
    assert(table.size==1);
    assert(!sys_close_range(0,99,0) && !table.head && closes[1301]==4);
}
static void append_process(lock_queue &queue,pcb_t process,size_t index)
{
    auto *entry=static_cast<lock_node *>(checked_malloc(sizeof(lock_node)));
    *entry={process,nullptr,queue.tail,index};
    if(queue.tail)queue.tail->next=entry;else queue.head=entry;
    queue.tail=entry;if(!queue.rr_cursor)queue.rr_cursor=entry;++queue.size;
}
static void exclusive_waiters_and_abandoned_claims()
{
    lock_queue children;
    process_state.child_pcb=&children;
    auto *child=new process{nullptr};child->pid=222;child->status=ZOMBIE;
    child->parent_task=&process_state;child->fd_cleanup_state=2;
    append_process(children,child,0);append_process(processes,child,0);
    task first{&process_state};
    pause_copy=true;copy_fault=true;copy_entered=false;copy_continue=false;
    std::atomic<int64_t> result{0};
    std::thread waiter([&]{current=&first;auto *selected=wait4_find_zombie_child(&process_state,222);
        assert(selected==child);int status;result=int64_t(wait4_reap_child(&process_state,selected,&status));});
    while(!copy_entered.load())std::this_thread::yield();
    assert(!wait4_find_zombie_child(&process_state,222) && wait4_has_child(&process_state,222));
    assert(!detach_process_child(child) && child->wait_owner==&first);
    copy_continue=true;waiter.join();pause_copy=false;copy_fault=false;
    assert(result==-EFAULT && child->status==ZOMBIE && !child->wait_owner);
    auto *abandoned=new task{&process_state};current=abandoned;
    assert(wait4_find_zombie_child(&process_state,222)==child);
    abandoned->status=DEATH;current=&owner;cpu.current_task=abandoned;
    process_reap_wait_claims();assert(child->wait_owner==abandoned && child->status==WAIT);
    cpu.current_task=nullptr;process_reap_wait_claims();
    assert(!child->wait_owner && child->status==ZOMBIE);delete abandoned;
    process_reap_wait_claims(); // No dangling pointer to the freed waiter.
    assert(wait4_find_zombie_child(&process_state,222)==child);
    actual_collection=true;int status;
    assert(wait4_reap_child(&process_state,child,&status)==222);
    actual_collection=false;
    assert(!wait4_has_child(&process_state,222) && !children.head && !processes.head);
    process_state.child_pcb=nullptr;
}
static void collection_reparents_existing_nodes()
{
    lock_queue children,grandchildren;
    process_state.child_pcb=&children;
    auto *child=new process{nullptr};child->pid=333;child->status=ZOMBIE;
    child->parent_task=&process_state;child->child_pcb=&grandchildren;
    auto *grandchild=new process{nullptr};grandchild->pid=334;grandchild->status=ZOMBIE;
    grandchild->parent_task=child;
    append_process(children,child,0);append_process(grandchildren,grandchild,0);
    append_process(processes,child,0);append_process(processes,grandchild,1);
    assert(wait4_find_zombie_child(&process_state,333)==child);
    actual_collection=true;int status;
    assert(wait4_reap_child(&process_state,child,&status)==333);
    assert(grandchild->parent_task==kernel_group && grandchild->status==DEATH && adopted_children.size==1);
    assert(!grandchildren.head && processes.head->data==grandchild);
    process_complete_wait(grandchild);actual_collection=false;
    assert(!adopted_children.head && !processes.head && !children.head);
    process_state.child_pcb=nullptr;
}
static void two_file_operations_keep_both_original_handles()
{
    for(unsigned which=0;which<2;++which)
    {
        unsigned source=1400+which*2,destination=source+1;
        assert(fd_install_handle(&process_state,handle(source),7,true)==7);
        assert(fd_install_handle(&process_state,handle(destination),8,true)==8);
        close_in_io=close_both_in_io=true;observed.clear();
        uint64_t result=which?sys_sendfile(8,7,nullptr,4):sys_copy_file_range(7,nullptr,8,nullptr,4,0);
        assert(result==4 && observed.size()==2 && observed[0]==source && observed[1]==destination);
        assert(closes[source]==1 && closes[destination]==1);drain();
    }
    assert(fd_install_handle(&process_state,handle(1410),7,true)==7);
    assert(sys_lseek(7,5,SEEK_SET)==5 && !sys_flock(7,1) && !sys_fadvise64(7,0,0,0));
    close_in_io=true;statfs info;assert(!sys_fstatfs(7,&info) && closes[1410]==1);drain();
}

static void terminal_stderr_does_not_wait_for_serial()
{
    assert(fd_install_handle(&process_state, handle(1500), 1, true) == 1);
    assert(fd_install_handle(&process_state, handle(1501), 2, true) == 2);
    process_state.linux_abi = true;
    serial_stalled = true;
    uint8_t byte = 'x';
    for (unsigned i = 0; i < 1024; ++i)
        assert(sys_write(2, &byte, 1) == 1);
    assert(sys_write(1, &byte, 1) == 1 && mirrored_writes == 0);
    assert(observed.back() == 1500);
    serial_stalled = false;
    trace_stdio = true;
    assert(sys_write(1, &byte, 1) == 1 && sys_write(2, &byte, 1) == 1);
    assert(mirrored_writes == 2); // Package-manager tracing remains available.
    trace_stdio = false;
    process_state.linux_abi = false;
    drain();
    assert(closes[1500] == 1 && closes[1501] == 1);
}
static void shared_positions_and_positional_io()
{
    uint8_t bytes[8] = {};
    assert(fd_install_handle(&process_state, handle(1600), 7, true) == 7);
    assert(sys_write(7, bytes, 3) == 3 && sys_dup2(7, 8) == 8);
    assert(sys_write(8, bytes, 4) == 4 && sys_lseek(7, 0, SEEK_CUR) == 7);
    assert(sys_pwrite(8, bytes, 2, 35) == 2 && sys_lseek(7, 0, SEEK_CUR) == 7);
    assert(sys_pread(8, bytes, 2, 35) == 2 && sys_lseek(7, 0, SEEK_CUR) == 7);
    assert(sys_lseek(8, 2, SEEK_SET) == 2 && sys_lseek(7, 0, SEEK_CUR) == 2);
    task writer{&process_state};
    std::thread first([&] { current = &owner; for (unsigned i = 0; i < 500; ++i) assert(sys_write(7, bytes, 1) == 1); });
    std::thread second([&] { current = &writer; for (unsigned i = 0; i < 500; ++i) assert(sys_write(8, bytes, 1) == 1); });
    first.join(); second.join();
    assert(sys_lseek(7, 0, SEEK_CUR) == 1002 && sys_lseek(8, 0, SEEK_CUR) == 1002);
    assert(!sys_close(7));
    assert(sys_write(8, bytes, 3) == 3 && sys_lseek(8, 0, SEEK_CUR) == 1005);
    drain();
}

static void fork_snapshot_offsets_close_reuse_and_oom()
{
    assert(fd_install_handle(&process_state, handle(1610), 7, true) == 7);
    assert(fd_install_handle(&process_state, handle(1611), 19, true) == 19);
    assert(sys_lseek(7, 10, SEEK_SET) == 10 && sys_lseek(19, 20, SEEK_SET) == 20);
    fd_mark_cloexec(&process_state, 7, 7);
    int baseline = allocations;
    for (int failure = 0; failure < 14; ++failure)
    {
        allocation_fail = failure;
        lock_queue *copy = fd_clone_process_table(&process_state);
        allocation_fail = -1;
        if (copy)
        {
            assert(copy->size == 2 && copy->head->index == 7 && copy->tail->index == 19);
            while (auto *value = fd_detach_first(copy)) fd_retire_handle(value);
            queue_destroy(copy);
        }
        assert(allocations == baseline && owned_queues.empty());
    }
    duplicate_hook = [] {
        assert(!locks);
        assert(!fd_retire_handle(fd_detach_descriptor(&process_state, 7)));
        assert(fd_install_handle(&process_state, handle(1612), 7, true) == 7);
    };
    lock_queue *copy = fd_clone_process_table(&process_state);
    assert(copy && copy->size == 2);
    process child{copy};
    {
        FdOperation pin;
        assert(!pin.acquire_process(&child, 7) && pin.get()->node->id == 1610 && (pin.get()->flags & O_CLOEXEC));
    }
    task child_task{&child};
    current = &child_task;
    uint8_t bytes[4] = {};
    assert(sys_write(19, bytes, 4) == 4);
    current = &owner;
    assert(sys_lseek(19, 0, SEEK_CUR) == 24 && sys_lseek(7, 0, SEEK_CUR) == 0);
    while (auto *value = fd_detach_first(copy)) fd_retire_handle(value);
    queue_destroy(copy);
    drain();
}

static void abandoned_position_owner_is_cleared_before_free()
{
    assert(fd_install_handle(&process_state, handle(1620), 7, true) == 7 && sys_dup2(7, 8) == 8);
    auto *dead = new task{&process_state};
    current = dead;
    int error;
    auto *ticket = fd_operation_acquire(7, error);
    assert(ticket && !error);
    auto *value = fd_operation_handle(ticket);
    void *stack = checked_malloc(sizeof(FdPositionScope));
    auto *scope = new (stack) FdPositionScope(value);
    assert(!scope->error());
    value->offset = 42;
    assert(!fd_retire_handle(fd_detach_descriptor(&process_state, 7)));
    dead->status = DEATH; cpu.current_task = dead;
    assert(!fd_operation_thread_exit(dead));
    cpu.current_task = nullptr;
    assert(fd_operation_thread_exit(dead));
    delete dead;
    // A killed kernel stack never unwinds its RAII objects.
    checked_free(stack);
    current = &owner;
    assert(sys_lseek(8, 0, SEEK_CUR) == 42);
    uint8_t byte = 0;
    assert(sys_write(8, &byte, 1) == 1 && sys_lseek(8, 0, SEEK_CUR) == 43);
    drain();
}

int main()
{
    kernel_process.child_pcb=&adopted_children;kernel_process.pid=0;
    current=&owner;simple_lifetimes();abandoned_owner();replacement_and_cloexec();handlers();concurrent_close();
    table_detachment_before_pin();quiescent_process_cleanup();
    pipe_creation_unwind();
    close_and_duplicate_handlers();
    exclusive_waiters_and_abandoned_claims();collection_reparents_existing_nodes();
    two_file_operations_keep_both_original_handles();
    terminal_stderr_does_not_wait_for_serial();
    shared_positions_and_positional_io();
    fork_snapshot_offsets_close_reuse_and_oom();
    abandoned_position_owner_is_cleared_before_free();
    assert(!allocations && !locks);puts("FD operation lifetimes: IO close/reuse, vector identity, endpoint accounting, OOM and quiescent task cleanup passed");
}
