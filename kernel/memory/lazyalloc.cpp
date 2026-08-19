#include <proto.hpp>
#include <cpu/regio.h>
#include <mm/lazyalloc.h>
#include <errno.h>

#define LAZY_DEBUG_EVENT_COUNT 256

typedef struct lazy_debug_event
{
    uint64_t sequence;
    uint64_t pid;
    uint64_t tid;
    uint64_t address;
    uint64_t length;
    uint64_t physical;
    uint64_t pte;
    uint32_t cpu;
    uint8_t  operation;
} lazy_debug_event_t;

static lazy_debug_event_t lazy_debug_events[LAZY_DEBUG_EVENT_COUNT];
static volatile uint64_t  lazy_debug_sequence;

enum
{
    LAZY_DEBUG_RESERVE = 1,
    LAZY_DEBUG_MATERIALIZE,
    LAZY_DEBUG_UNMAP_INFO,
    LAZY_DEBUG_UNMAP_PAGE,
    LAZY_DEBUG_USER_WRITE,
};

static bool lazy_debug_process(pcb_t process)
{
    return process != NULL && strcmp(process->name, "fc-match") == 0;
}

static void lazy_debug_record(pcb_t process, uint8_t operation, uint64_t address, uint64_t length,
                              uint64_t physical, uint64_t pte)
{
    if (!lazy_debug_process(process)) return;

    uint64_t sequence = __atomic_add_fetch(&lazy_debug_sequence, 1, __ATOMIC_RELAXED);
    lazy_debug_event_t *event = &lazy_debug_events[(sequence - 1) % LAZY_DEBUG_EVENT_COUNT];
    tcb_t task = get_current_task();
    event->pid = process->pid;
    event->tid = task != NULL ? task->tid : 0;
    event->address = address;
    event->length = length;
    event->physical = physical;
    event->pte = pte;
    event->cpu = (uint32_t)lapic_id();
    event->operation = operation;
    __atomic_store_n(&event->sequence, sequence, __ATOMIC_RELEASE);
}

void lazy_debug_record_page_unmap(pcb_t process, uint64_t address, uint64_t physical, uint64_t pte)
{
    lazy_debug_record(process, LAZY_DEBUG_UNMAP_PAGE, address, PAGE_SIZE, physical, pte);
}

void lazy_debug_record_user_write(pcb_t process, uint64_t address, size_t length, const void *source)
{
    if (!lazy_debug_process(process) || source == NULL) return;
    uint64_t first = 0;
    size_t first_bytes = MIN(length, sizeof(first));
    memcpy(&first, source, first_bytes);
    lazy_debug_record(process, LAZY_DEBUG_USER_WRITE, address, length, (uint64_t)(uintptr_t)source, first);
}

static const char *lazy_debug_operation_name(uint8_t operation)
{
    switch (operation)
    {
    case LAZY_DEBUG_RESERVE:
        return "reserve";
    case LAZY_DEBUG_MATERIALIZE:
        return "materialize";
    case LAZY_DEBUG_UNMAP_INFO:
        return "unmap-info";
    case LAZY_DEBUG_UNMAP_PAGE:
        return "unmap-page";
    case LAZY_DEBUG_USER_WRITE:
        return "user-write";
    default:
        return "unknown";
    }
}

static void *lazy_queue_remove_index_locked(lock_queue *queue, size_t index)
{
    if (queue == NULL) return NULL;
    queue_foreach(queue, node)
    {
        if (node->index == index) return queue_remove_node_locked(queue, node);
    }
    return NULL;
}

void *virt_copy(void *ptr) {
    if (ptr == NULL) return NULL;
    mm_virtual_page_t *src_page = (mm_virtual_page_t *)ptr;
    mm_virtual_page_t *new_page = (mm_virtual_page_t *)malloc(sizeof(mm_virtual_page_t));
    new_page->start             = src_page->start;
    new_page->flags             = src_page->flags;
    new_page->count             = src_page->count;
    new_page->pte_flags         = src_page->pte_flags;
    new_page->index             = src_page->index;
    return new_page;
}

static bool lazy_range_end(uint64_t start, uint64_t count, uint64_t *end)
{
    if (end == NULL) return false;
    if (count > __UINT64_MAX__ / PAGE_SIZE) return false;
    uint64_t length = count * PAGE_SIZE;
    if (start > __UINT64_MAX__ - length) return false;
    *end = start + length;
    return true;
}

void lazy_debug_dump(pcb_t process, uint64_t address)
{
    if (!lazy_debug_process(process)) return;

    write_serial_fmt("[DEBUG-lazyheap] brk start=0x%llx current=0x%llx end=0x%llx probe=0x%llx\n",
                     process->brk_start, process->brk_current, process->brk_end, address);

    uint64_t sequence = __atomic_load_n(&lazy_debug_sequence, __ATOMIC_ACQUIRE);
    uint64_t first = sequence > LAZY_DEBUG_EVENT_COUNT ? sequence - LAZY_DEBUG_EVENT_COUNT + 1 : 1;
    for (uint64_t current = first; current <= sequence; current++)
    {
        lazy_debug_event_t *event = &lazy_debug_events[(current - 1) % LAZY_DEBUG_EVENT_COUNT];
        if (__atomic_load_n(&event->sequence, __ATOMIC_ACQUIRE) != current || event->pid != process->pid) continue;
        write_serial_fmt("[DEBUG-lazyheap] seq=%llu op=%s pid=%llu tid=%llu cpu=%u va=0x%llx len=0x%llx "
                         "phys=0x%llx pte=0x%llx\n",
                         event->sequence, lazy_debug_operation_name(event->operation), event->pid, event->tid,
                         event->cpu, event->address, event->length, event->physical, event->pte);
    }

    spin_lock(&process->virt_queue->lock);
    queue_foreach(process->virt_queue, node)
    {
        mm_virtual_page_t *vpage = (mm_virtual_page_t *)node->data;
        uint64_t end = 0;
        if (vpage == NULL || !lazy_range_end(vpage->start, vpage->count, &end)) continue;
        if ((address >= vpage->start && address < end) ||
            (vpage->start >= process->brk_start && vpage->start < process->brk_current))
        {
            write_serial_fmt("[DEBUG-lazyheap] info index=%llu start=0x%llx end=0x%llx count=%llu "
                             "flags=0x%llx pte=0x%llx\n",
                             vpage->index, vpage->start, end, vpage->count, vpage->flags, vpage->pte_flags);
        }
    }
    spin_unlock(&process->virt_queue->lock);

    uint64_t start = address >= 0x40 ? (address - 0x40) & ~7ULL : 0;
    write_serial_fmt("[DEBUG-lazyheap] memory start=0x%llx\n", start);
    for (size_t i = 0; i < 16; i++)
    {
        uint64_t va = start + i * sizeof(uint64_t);
        uint64_t physical = translate_address(process->pagedir, va);
        if (physical == 0)
            write_serial_fmt("  0x%llx=??\n", va);
        else
            write_serial_fmt("  0x%llx=0x%llx phys=0x%llx\n", va, *(uint64_t *)phys_to_virt(physical), physical);
    }

    uint64_t target_physical = translate_address(process->pagedir, address);
    if (target_physical != 0)
    {
        page_t *target_page = get_page(target_physical & PAGE_MASK);
        uint64_t before = *(volatile uint64_t *)(uintptr_t)address;
        flush_tlb(address);
        uint64_t after = *(volatile uint64_t *)(uintptr_t)address;
        write_serial_fmt("[DEBUG-lazyheap] active-cr3 va=0x%llx before=0x%llx after-invlpg=0x%llx "
                         "table-phys=0x%llx refcount=%d\n",
                         address, before, after, target_physical,
                         target_page != NULL ? __atomic_load_n(&target_page->refcount, __ATOMIC_ACQUIRE) : -1);
    }
}

errno_t lazy_tryalloc(pcb_t pcb, uint64_t address) {
    if (pcb == NULL || pcb->pagedir == NULL || pcb->virt_queue == NULL) return -EFAULT;

    mm_virtual_page_t *virt_page = NULL;
    spin_lock(&pcb->virt_queue->lock);
    queue_foreach(pcb->virt_queue, node) {
        mm_virtual_page_t *vpage = (mm_virtual_page_t *)node->data;
        if (address >= vpage->start && address < vpage->start + vpage->count * PAGE_SIZE) {
            virt_page = vpage;
            break;
        }
    }
    if (virt_page == NULL) {
        spin_unlock(&pcb->virt_queue->lock);
        return -1;
    } else {
        if (!(virt_page->pte_flags & PTE_PRESENT)) {
            spin_unlock(&pcb->virt_queue->lock);
            return -EACCES;
        }

        size_t   fault_index = (address - virt_page->start) / PAGE_SIZE;
        uint64_t page_addr   = virt_page->start + fault_index * PAGE_SIZE;

        // A stale non-present TLB entry must never replace a live PTE.
        if (translate_address(pcb->pagedir, page_addr) != 0) {
            spin_unlock(&pcb->virt_queue->lock);
            return -EALREADY;
        }

        mm_virtual_page_t *left  = NULL;
        mm_virtual_page_t *right = NULL;

        if (fault_index > 0) {
            left = (mm_virtual_page_t*)malloc(sizeof(mm_virtual_page_t));
            if (left == NULL) {
                spin_unlock(&pcb->virt_queue->lock);
                return -ENOMEM;
            }
            left->start     = virt_page->start;
            left->count     = fault_index;
            left->flags     = virt_page->flags;
            left->pte_flags = virt_page->pte_flags;
        }

        if (fault_index + 1 < virt_page->count) {
            right = (mm_virtual_page_t*)malloc(sizeof(mm_virtual_page_t));
            if (right == NULL) {
                free(left);
                spin_unlock(&pcb->virt_queue->lock);
                return -ENOMEM;
            }
            right->start     = virt_page->start + (fault_index + 1) * PAGE_SIZE;
            right->count     = virt_page->count - fault_index - 1;
            right->flags     = virt_page->flags;
            right->pte_flags = virt_page->pte_flags;
        }

        uint64_t phys = alloc_frames(1);
        if (phys == 0) {
            free(left);
            free(right);
            spin_unlock(&pcb->virt_queue->lock);
            return -ENOMEM;
        }
        page_map_to(pcb->pagedir, page_addr, phys, virt_page->pte_flags | PTE_FRAME_ALLOCATED);

        // 直接通过物理地址映射到内核空间来清零页面，不需要切换页目录
        memset((void *)phys_to_virt(phys), 0, PAGE_SIZE);
        lazy_debug_record(pcb, LAZY_DEBUG_MATERIALIZE, page_addr, PAGE_SIZE, phys,
                          virt_page->pte_flags | PTE_FRAME_ALLOCATED);

        if (left != NULL) {
            left->index     = queue_enqueue_locked(pcb->virt_queue, left);
            if (left->index == (size_t)-1) {
                unmap_page(pcb->pagedir, page_addr);
                free(left);
                free(right);
                spin_unlock(&pcb->virt_queue->lock);
                return -ENOMEM;
            }
        }

        if (right != NULL) {
            right->index     = queue_enqueue_locked(pcb->virt_queue, right);
            if (right->index == (size_t)-1) {
                if (left != NULL) {
                    mm_virtual_page_t *removed =
                        (mm_virtual_page_t *)lazy_queue_remove_index_locked(pcb->virt_queue, left->index);
                    free(removed);
                }
                unmap_page(pcb->pagedir, page_addr);
                free(right);
                spin_unlock(&pcb->virt_queue->lock);
                return -ENOMEM;
            }
        }

        // 移除原始 mm_virtual_page
        lazy_queue_remove_index_locked(pcb->virt_queue, virt_page->index);
        free(virt_page);
        spin_unlock(&pcb->virt_queue->lock);
        return EOK;
    }
}

void unmap_virtual_page(pcb_t process, uint64_t vaddr, size_t length) {
    if (process == NULL || process->virt_queue == NULL || length == 0) return;
    uint64_t vaddr_end = 0;
    if (vaddr > __UINT64_MAX__ - length) return;
    vaddr_end = vaddr + length;

    spin_lock(&process->virt_queue->lock);
    for (;;) {
        lock_node *match = NULL;
        queue_foreach(process->virt_queue, node) {
            mm_virtual_page_t *virtual_page = (mm_virtual_page_t *)node->data;
            uint64_t page_end = 0;
            if (virtual_page == NULL || !lazy_range_end(virtual_page->start, virtual_page->count, &page_end))
                continue;
            if (page_end > vaddr && virtual_page->start < vaddr_end) {
                match = node;
                break;
            }
        }
        if (match == NULL) break;

        mm_virtual_page_t *vpage = (mm_virtual_page_t *)match->data;
        uint64_t start = vpage->start;
        uint64_t end = 0;
        if (!lazy_range_end(start, vpage->count, &end)) break;
        uint64_t removed_start = MAX(start, vaddr);
        uint64_t removed_end = MIN(end, vaddr_end);
        lazy_debug_record(process, LAZY_DEBUG_UNMAP_INFO, removed_start, removed_end - removed_start, 0,
                          vpage->pte_flags);

        mm_virtual_page_t *left = NULL;
        mm_virtual_page_t *right = NULL;
        if (vaddr > start) {
            left = (mm_virtual_page_t *)malloc(sizeof(mm_virtual_page_t));
            if (left == NULL) break;
            *left = *vpage;
            left->start = start;
            left->count = (vaddr - start) / PAGE_SIZE;
        }
        if (vaddr_end < end) {
            right = (mm_virtual_page_t *)malloc(sizeof(mm_virtual_page_t));
            if (right == NULL) {
                free(left);
                break;
            }
            *right = *vpage;
            right->start = vaddr_end;
            right->count = (end - vaddr_end) / PAGE_SIZE;
        }

        size_t left_index = (size_t)-1;
        if (left != NULL) {
            left_index = queue_enqueue_locked(process->virt_queue, left);
            if (left_index == (size_t)-1) {
                free(left);
                free(right);
                break;
            }
            left->index = left_index;
        }
        if (right != NULL) {
            right->index = queue_enqueue_locked(process->virt_queue, right);
            if (right->index == (size_t)-1) {
                if (left != NULL) free(lazy_queue_remove_index_locked(process->virt_queue, left_index));
                free(right);
                break;
            }
        }

        queue_remove_node_locked(process->virt_queue, match); //删掉信息
        free(vpage);                                           // 释放信息
    }
    spin_unlock(&process->virt_queue->lock);
}

bool lazy_infoalloc(pcb_t process, uint64_t vaddr, size_t length, uint64_t page_flags,
                    uint64_t flags) {
    uint64_t count = (length + PAGE_SIZE - 1) / PAGE_SIZE;
    if (process == NULL || process->virt_queue == NULL || count == 0) return false;

    if (flags & MAP_FIXED) {
        unmap_virtual_page(process, vaddr, length);
        unmap_page_range(get_current_directory(), vaddr, length);
        page_map_range_to_random(get_current_directory(), vaddr, length, page_flags);
        return true;
    } else {
        uint64_t new_start = vaddr;
        uint64_t new_end   = 0;
        if (!lazy_range_end(new_start, count, &new_end)) return false;

        spin_lock(&process->virt_queue->lock);
        while (true) {
            mm_virtual_page_t candidate;
            memset(&candidate, 0, sizeof(candidate));
            lock_node *match = NULL;
            queue_foreach(process->virt_queue, node) {
                mm_virtual_page_t *vpage = (mm_virtual_page_t *)node->data;
                uint64_t           vpage_end;
                if (vpage == NULL || vpage->flags != flags || vpage->pte_flags != page_flags) continue;
                if (!lazy_range_end(vpage->start, vpage->count, &vpage_end)) continue;
                if (new_end < vpage->start || new_start > vpage_end) continue;

                candidate = *vpage;
                match     = node;
                break;
            }
            if (match == NULL) break;

            mm_virtual_page_t *removed = (mm_virtual_page_t *)queue_remove_node_locked(process->virt_queue, match);
            if (removed == NULL) continue;

            uint64_t removed_end = 0;
            if (lazy_range_end(removed->start, removed->count, &removed_end)) {
                new_start = MIN(new_start, removed->start);
                new_end   = MAX(new_end, removed_end);
            }
            free(removed);
        }
        spin_unlock(&process->virt_queue->lock);

        mm_virtual_page_t *virt_page = (mm_virtual_page_t*)malloc(sizeof(mm_virtual_page_t));
        if (virt_page == NULL) return false;
        // not_null_assets(virt_page, "Out of memory for virtual page allocation");
        virt_page->start     = new_start;
        virt_page->count     = (new_end - new_start) / PAGE_SIZE;
        virt_page->flags     = flags;
        virt_page->pte_flags = page_flags;
        spin_lock(&process->virt_queue->lock);
        virt_page->index     = queue_enqueue_locked(process->virt_queue, virt_page);
        spin_unlock(&process->virt_queue->lock);
        if (virt_page->index == (size_t)-1) {
            free(virt_page);
            return false;
        }
        lazy_debug_record(process, LAZY_DEBUG_RESERVE, virt_page->start, virt_page->count * PAGE_SIZE, 0,
                          virt_page->pte_flags);
        return true;
    }
}

void lazy_free(pcb_t process) {
    if (process == NULL || process->virt_queue == NULL) return;
    spin_lock(&process->virt_queue->lock);
    while (process->virt_queue->head != NULL) {
        mm_virtual_page_t *virt_page =
            (mm_virtual_page_t *)queue_remove_node_locked(process->virt_queue, process->virt_queue->head);
        free(virt_page);
    }
    spin_unlock(&process->virt_queue->lock);
}
