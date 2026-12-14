// The production serial driver/formatter is included below; only privileged
// I/O, CPU flags, task creation and scheduler waits are adapted for the host.
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <new>
#include <string>
#include <thread>
#include <vector>

enum TaskStatus { START, RUNNING, WAIT, DEATH, OUT };
static constexpr unsigned TASK_IDLE_LEVEL = 0;
struct thread_control_block
{
    unsigned tid;
    TaskStatus status = RUNNING;
    bool referenced = true;
    unsigned task_level = 1;
};
using tcb_t = thread_control_block *;
using pcb_t = void *;
struct PROCESSOR_INFO { uint64_t scheduler_disable_depth; };
static volatile bool scheduler_boot_ready;
static thread_local PROCESSOR_INFO cpu{};
static PROCESSOR_INFO *get_current_cpu() { return &cpu; }
extern "C" void serial_runtime_panic() __attribute__((weak));
#include "scheduler_gate_production.inc"

static thread_control_block producer{1}, worker{2}, other{3};
static thread_local tcb_t current_task = &producer;
static thread_local bool irq_enabled = true;
static thread_local unsigned spin_depth;
static thread_local const void *held_spins[16];
static const void *tx_queue_lock_for_audit;
static bool uart_ready = true, initializing;
static bool uart_fifo_supported = true;
static bool runtime_phase, emergency_phase;
static bool window_lifetime_held;
static uint64_t service_clock_ns, service_clock_step_ns = 1000;
static uint64_t uart_reads, uart_writes, max_uart_reads = 1000000;
static std::atomic<unsigned> sleeps{}, yields{}, created_workers{};
static bool worker_creation_fails;
static std::string transmitted, console_text, file_capture, crash_capture;
static bool check_capture;
static std::vector<std::string> observed;
static unsigned observer_flushes;
static std::function<void()> uart_hook;
static std::function<void(const char *)> observer_hook;
static void (*wait_hook)();
static void (*created_entry)(void *);
static void *created_argument;
struct WorkerPause {};
struct TaskKilled {};

struct spin_t { volatile long lock; long rflags; };
#define SPIN_INIT (spin_t){0,0}
static void spin_lock(spin_t *lock)
{
    bool entry = irq_enabled;
    unsigned attempts = 0;
    for (;;)
    {
        irq_enabled = false;
        if (!__atomic_exchange_n(&lock->lock, 1, __ATOMIC_ACQUIRE)) break;
        irq_enabled = entry;
        assert(++attempts < 10000 && "Serial transport tried to wait on an unavailable IRQ/fatal lock");
        std::this_thread::yield();
    }
    lock->rflags = entry;
    assert(spin_depth < 16);
    held_spins[spin_depth] = lock;
    ++spin_depth;
}
static void spin_unlock(spin_t *lock)
{
    assert(spin_depth && lock->lock);
    assert(held_spins[spin_depth - 1] == lock);
    bool entry = lock->rflags;
    --spin_depth;
    __atomic_store_n(&lock->lock, 0, __ATOMIC_RELEASE);
    irq_enabled = entry;
}
static void spin_init(spin_t *lock) { assert(!spin_depth); *lock = SPIN_INIT; }
static bool are_interrupts_enabled() { return irq_enabled; }
static tcb_t get_current_task() { return current_task; }
static bool scheduler_task_referenced(tcb_t task)
{
    for (unsigned i = 0; i < spin_depth; ++i) assert(held_spins[i] != tx_queue_lock_for_audit);
    return task && task->referenced;
}
static bool no_interrupt;
static uint64_t nanoTime()
{
    assert(!spin_depth && irq_enabled && !scheduler_disable_depth());
    service_clock_ns += service_clock_step_ns;
    return service_clock_ns;
}
#define open_interrupt (irq_enabled = true)
#define close_interrupt (irq_enabled = false)
static void enable_intr() { irq_enabled = true; }
static void disable_intr() { irq_enabled = false; }
static void cpu_relax() {}

static uint8_t inb(uint16_t port)
{
    if (initializing && port == 0x3f8) return 0xae;
    if (initializing && port == 0x3fa) return uart_fifo_supported ? 0xc0 : 0;
    if (port == 0x3fd)
    {
        assert(++uart_reads < max_uart_reads && "UART-not-ready polling must have a finite bound");
        if (runtime_phase && !emergency_phase)
            assert(irq_enabled && !spin_depth && !scheduler_disable_depth() && current_task == &worker);
        if (uart_hook) { auto hook = std::move(uart_hook); uart_hook = nullptr; hook(); }
        return uart_ready ? 0x20 : 0;
    }
    return 0;
}
static void outb(uint16_t port, uint8_t byte)
{
    if (initializing || port != 0x3f8) return;
    if (runtime_phase && !emergency_phase)
        assert(irq_enabled && !spin_depth && !scheduler_disable_depth() && current_task == &worker);
    ++uart_writes;
    transmitted.push_back(static_cast<char>(byte));
}
static void console_write(const char *text)
{
    assert(!spin_depth);
    if (runtime_phase && !emergency_phase)
        assert(irq_enabled && !scheduler_disable_depth() && current_task == &worker);
    console_text += text;
}
extern "C" void serial_output_observer(const char *text) __attribute__((weak));
static size_t create_kernel_thread(void *entry, void *argument, const char *, pcb_t)
{
    assert(!spin_depth);
    ++created_workers;
    if (worker_creation_fails) return static_cast<size_t>(-ENOMEM);
    std::memcpy(&created_entry, &entry, sizeof(created_entry));
    created_argument = argument;
    return 2;
}
static void scheduler_yield()
{
    assert(!window_lifetime_held && !spin_depth && irq_enabled && !scheduler_disable_depth() &&
           scheduler_global_enabled());
    ++yields;
    if (wait_hook) wait_hook();
    else throw WorkerPause{};
}
static void scheduler_sleep_ns(uint64_t ns)
{
    assert(ns && !window_lifetime_held && !spin_depth && irq_enabled && !scheduler_disable_depth());
    ++sleeps;
    if (wait_hook) wait_hook();
    else throw WorkerPause{};
}

#define EXPORT_SYMBOL(name)
#define LOG_CONFIG_OVERLAY_ENABLED (1ULL << 0)
#define LOG_CONFIG_RECORD_LOGS (1ULL << 1)
#define LOG_CONFIG_CATEGORY_MASK (0x7cULL)
#define LOG_CONFIG_VALID_MASK (LOG_CONFIG_OVERLAY_ENABLED | LOG_CONFIG_RECORD_LOGS | LOG_CONFIG_CATEGORY_MASK)
#define LOG_CONFIG_DEFAULT LOG_CONFIG_VALID_MASK
#define OPENXJ380_INPUT_OUTPUT_DISABLED 0
#define IS_DIGIT(c) ((c) >= '0' && (c) <= '9')
#define sprintf serial_test_sprintf
#define snprintf serial_test_snprintf
static int serial_test_snprintf(char *, size_t, const char *, ...);
static void write_serial_string(const char *);
static void serial_log_config_set(uint64_t);
#include "serial_production.inc"
#undef sprintf
#undef snprintf

void serial_log_append(const char *data, size_t length)
{
    if (check_capture) file_capture.append(data, length);
}

extern "C" void serial_crash_record(const char *data, size_t length)
{
    if (check_capture) crash_capture.append(data, length);
}

extern "C" void serial_output_observer(const char *text)
{
    assert(!spin_depth);
    if (text) observed.emplace_back(text);
    else ++observer_flushes;
    if (text && observer_hook)
    {
        auto hook = std::move(observer_hook);
        observer_hook = nullptr;
        hook(text);
    }
}

static void init_transport()
{
    current_task = nullptr; // Real early serial initialization precedes task setup.
    initializing = true;
    assert(init_serial() == 0);
    initializing = false;
    tx_queue_lock_for_audit = &serial_tx_lock;
    transmitted.clear(); console_text.clear(); observed.clear(); observer_flushes = 0;
    uart_reads = uart_writes = 0;
}

// A host task switch temporarily supplies the worker's real safety context.
// The service body and its queue decisions are the actual production helper.
template<class Function> static auto as_worker(Function function) -> decltype(function())
{
    tcb_t saved_task = current_task;
    bool saved_irq = irq_enabled;
    uint64_t saved_depth = cpu.scheduler_disable_depth;
    current_task = &worker; irq_enabled = true; cpu.scheduler_disable_depth = 0;
    try
    {
        auto result = function();
        current_task = saved_task; irq_enabled = saved_irq; cpu.scheduler_disable_depth = saved_depth;
        return result;
    }
    catch (...)
    {
        current_task = saved_task; irq_enabled = saved_irq; cpu.scheduler_disable_depth = saved_depth;
        throw;
    }
}
static bool bounded_service()
{
    auto reads = uart_reads, writes = uart_writes;
    bool progress = serial_tx_service_once();
    assert(uart_reads - reads <= 1);
    assert(uart_writes - writes <= (uart_fifo_supported ? 16 : 1));
    return progress;
}
static bool service_once() { return as_worker([] { return bounded_service(); }); }
static void drain()
{
    unsigned steps = 0;
    while (service_once()) assert(++steps < 100000);
}
static void progress_wait() { service_once(); }
static void cooperative_wait() { std::this_thread::yield(); }
static void killed_wait() { throw TaskKilled{}; }
static SerialRecordWriter *open_abandoned_record(char byte, size_t count)
{
    // Kernel forced termination does not run C++ destructors. Keep a genuine
    // production Writer alive but permanently stop its producer at this
    // publication boundary; reclaim only the host storage after recovery.
    auto *record = new SerialRecordWriter(false);
    std::string text(count, byte);
    record->append(text.c_str());
    return record;
}
static void start_runtime()
{
    current_task = &producer;
    assert(!scheduler_global_enabled());
    assert(serial_runtime_start());
    assert(created_workers == 1 && created_entry);
    assert(serial_runtime_start() && created_workers == 1);
    scheduler_start();
    runtime_phase = true;
    try
    {
        as_worker([] { created_entry(created_argument); return 0; });
        assert(false && "The permanent worker should reach its scheduler wait");
    }
    catch (const WorkerPause &) {}
    assert(irq_enabled && !spin_depth && scheduler_global_enabled());
    transmitted.clear(); console_text.clear(); observed.clear(); observer_flushes = 0;
    uart_reads = uart_writes = 0; sleeps = yields = 0;
}

static void test_boot()
{
    assert(!scheduler_global_enabled());
    irq_enabled = false;
    write_serial_fmt("boot %s %d 0x%llx\n", "ready", 7, 0x123456789abcdef0ULL);
    assert(transmitted == "boot ready 7 0x123456789abcdef0\n");
    assert(console_text == transmitted);
    assert(!created_workers && !sleeps && !yields);
    uart_ready = false;
    auto before = uart_reads;
    write_serial_string("stalled boot remains bounded\n");
    assert(uart_reads - before < 1000000 && !scheduler_global_enabled() && !irq_enabled);
    uart_ready = true;
    write_serial_string("boot recovered\n");
    assert(transmitted.find("stalled boot remains bounded\n") != std::string::npos);
    assert(transmitted.substr(transmitted.size() - 15) == "boot recovered\n");
    assert(console_text == transmitted && !irq_enabled);
}
static void test_runtime()
{
    start_runtime();
    irq_enabled = false; cpu.scheduler_disable_depth = 3;
    auto reads = uart_reads, writes = uart_writes;
    write_serial('>');
    write_serial_string("raw ");
    write_serial_fmt("nested=%d\n", 7);
    assert(!irq_enabled && scheduler_disable_depth() == 3 && scheduler_global_enabled());
    assert(!scheduler_is_enabled() && uart_reads == reads && uart_writes == writes);
    irq_enabled = true; cpu.scheduler_disable_depth = 0;
    uart_ready = false;
    service_once();
    assert(uart_reads - reads <= 1 && transmitted.empty());
    assert(irq_enabled && !spin_depth && !scheduler_disable_depth());
    uart_ready = true;
    drain();
    assert(transmitted == ">raw nested=7\n" && console_text == "raw nested=7\n");
    assert(irq_enabled && !spin_depth && !scheduler_disable_depth());
}
static void test_formatter()
{
    start_runtime(); wait_hook = progress_wait;
    std::string large(8 * kSerialTxRecordBytes + 17, 'L');
    write_serial_fmt("<%s>|%llu|%d|%016llx|%s\n", large.c_str(), 18446744073709551615ULL,
                     -17, 0x123456789abcdef0ULL, static_cast<const char *>(nullptr));
    drain();
    std::string expected = "<" + large + ">|18446744073709551615|-17|123456789abcdef0|(null)\n";
    assert(transmitted == expected && console_text == expected);
    assert(sleeps + yields > 0 && !serial_tx_dropped_records && !serial_tx_dropped_bytes);
    auto before = transmitted;
    write_serial_string(nullptr);
    drain();
    assert(transmitted == before);
}
static void test_prompt()
{
    start_runtime(); wait_hook = progress_wait;
    write_serial_string("xj380$ ");
    pr_info("online=%d", 2);
    write_serial_string("help\n");
    drain();
    const std::string expected = "xj380$ \n[XJ380 System Kernel][INFO] online=2\nxj380$ help\n";
    assert(transmitted == expected && console_text == expected);
    write_serial_fmt("%s", "xj380$ ");
    pr_info("formatted prompt");
    write_serial_string("go\n");
    drain();
    assert(transmitted == expected + "xj380$ \n[XJ380 System Kernel][INFO] formatted prompt\nxj380$ go\n");
    serial_wprintf("%s", "xj380$ ");
    pr_notice("wprintf prompt");
    write_serial_string("next\n");
    drain();
    assert(transmitted.find("xj380$ \n[XJ380 System Kernel][NOTICE] wprintf prompt\nxj380$ next\n") != std::string::npos);
    assert(console_text == transmitted);
    serial_log_config_set(LOG_CONFIG_OVERLAY_ENABLED);
    assert(!serial_logging_allowed());
    auto before = transmitted;
    pr_debug("hidden\n");
    write_serial_string("visible\n");
    drain();
    assert(transmitted == before + "visible\n");
    serial_log_config_set(UINT64_MAX);
    assert(serial_log_config_get() == LOG_CONFIG_VALID_MASK && serial_logging_allowed());
}
static void test_capacity()
{
    start_runtime();
    irq_enabled = false; cpu.scheduler_disable_depth = 2;
    for (size_t i = 0; i < kSerialTxRecords + 7; ++i) write_serial_string("q\n");
    assert(serial_tx_dropped_records > 0 && !uart_reads && !uart_writes && !sleeps && !yields);
    assert(!irq_enabled && scheduler_disable_depth() == 2 && scheduler_global_enabled());
    irq_enabled = true; cpu.scheduler_disable_depth = 0;
    wait_hook = progress_wait;
    write_serial_string("normal makes progress\n");
    drain();
    assert(transmitted.size() >= 22 && transmitted.substr(transmitted.size() - 22) == "normal makes progress\n");
    auto dropped = serial_tx_dropped_bytes;
    irq_enabled = false; cpu.scheduler_disable_depth = 1;
    std::string huge(4 * kSerialTxRecordBytes, 'I');
    auto reads = uart_reads;
    write_serial_string(huge.c_str());
    assert(serial_tx_dropped_bytes > dropped && uart_reads == reads && !irq_enabled && scheduler_disable_depth() == 1);
    irq_enabled = true; cpu.scheduler_disable_depth = 0;
    drain();
}
static void test_nonblocking()
{
    start_runtime();
    uart_ready = false;
    window_lifetime_held = true;
    assert(try_write_serial_fmt("mouse: click %d,%d\n", 115, 495));
    assert(serial_tx_count == 1 && serial_tx_records[serial_tx_head].closed &&
           serial_tx_records[serial_tx_head].owner == nullptr);
    for (size_t i = 1; i < kSerialTxRecords; ++i) assert(try_write_serial_fmt("queued=%u\n", (unsigned)i));
    auto head = serial_tx_head, tail = serial_tx_tail;
    assert(!try_write_serial_fmt("mouse: full queue\n"));
    assert(serial_tx_dropped_records == 1 && serial_tx_dropped_bytes == strlen("mouse: full queue\n"));
    assert(serial_tx_count == kSerialTxRecords && serial_tx_head == head && serial_tx_tail == tail);
    assert(!uart_reads && !uart_writes && transmitted.empty() && console_text.empty() && observed.empty());
    assert(!sleeps && !yields && !spin_depth && irq_enabled && scheduler_disable_depth() == 0);

    irq_enabled = false;
    cpu.scheduler_disable_depth = 3;
    assert(!try_write_serial_fmt("nested full queue\n"));
    assert(!irq_enabled && scheduler_disable_depth() == 3 && !sleeps && !yields && !spin_depth);
    cpu.scheduler_disable_depth = 0;
    irq_enabled = true;
    window_lifetime_held = false;
    uart_ready = true;
    drain();
    assert(transmitted.rfind("mouse: click 115,495\n", 0) == 0);
    size_t previous = 0;
    for (size_t i = 1; i < kSerialTxRecords; ++i)
    {
        auto at = transmitted.find("queued=" + std::to_string(i) + "\n", previous);
        assert(at != std::string::npos);
        previous = at + 1;
    }
    assert(transmitted.find("mouse: full queue") == std::string::npos);
    assert(console_text == transmitted);
}

static void test_nonblocking_truncation()
{
    start_runtime();
    uart_ready = false;
    std::string large(4 * kSerialTxRecordBytes + 17, 'G');
    window_lifetime_held = true;
    assert(!try_write_serial_fmt("%s", large.c_str()));
    assert(serial_tx_dropped_records == 1 && serial_tx_dropped_bytes == large.size() - kSerialTxRecordBytes);
    SerialTxRecord &record = serial_tx_records[serial_tx_head];
    assert(record.count == kSerialTxRecordBytes && record.truncated && record.closed && record.owner == nullptr);
    large.assign(large.size(), 'X'); // The queue must own a copy, never a caller pointer.
    assert(!uart_reads && !uart_writes && !sleeps && !yields && !spin_depth && irq_enabled);
    assert(scheduler_disable_depth() == 0 && console_text.empty() && observed.empty());
    window_lifetime_held = false;
    uart_ready = true;
    drain();
    assert(transmitted.substr(0, kSerialTxRecordBytes) == std::string(kSerialTxRecordBytes, 'G'));
    assert(transmitted.find("[serial: record truncated]") != std::string::npos);
    assert(try_write_serial_fmt("after truncation\n"));
    drain();
    assert(transmitted.find("after truncation\n") != std::string::npos && console_text == transmitted);
}

static void test_nonblocking_boot()
{
    irq_enabled = false;
    uart_ready = false;
    window_lifetime_held = true;
    for (size_t i = 0; i < kSerialTxRecords; ++i) assert(try_write_serial_fmt("early=%u\n", (unsigned)i));
    assert(!try_write_serial_fmt("early full queue\n"));
    assert(!uart_reads && !uart_writes && !sleeps && !yields && !created_workers && !spin_depth);
    assert(!irq_enabled && !scheduler_global_enabled() && !scheduler_disable_depth());
    assert(console_text.empty() && observed.empty());
    window_lifetime_held = false;
    uart_ready = true;
    drain();
    assert(transmitted.rfind("early=0\n", 0) == 0);
}

static bool try_log(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    bool accepted = try_vprintk(format, args);
    va_end(args);
    return accepted;
}

static void test_nonblocking_log()
{
    start_runtime();
    window_lifetime_held = true;
    serial_log_config_set(LOG_CONFIG_OVERLAY_ENABLED);
    assert(!try_log("hidden=%d\n", 1) && !serial_tx_count && !serial_tx_dropped_records);
    serial_log_config_set(LOG_CONFIG_DEFAULT);
    assert(try_log("network=%d\n", 7));
    assert(!uart_reads && !uart_writes && !sleeps && !yields && !spin_depth && irq_enabled);
    window_lifetime_held = false;
    drain();
    assert(transmitted == "[XJ380 System Kernel][MESSAGE] network=7\n" && console_text == transmitted);
}

static void test_batch_service()
{
    start_runtime();
    std::string payload(kSerialTxChunkBytes, 'B');
    for (size_t i = 0; i < kSerialTxRecords; ++i) assert(try_write_serial_fmt("%s", payload.c_str()));
    service_clock_step_ns = 0; // The work bound also holds with a stalled clock.
    auto run_turn = [] {
        try
        {
            as_worker([] { created_entry(created_argument); return 0; });
            assert(false);
        }
        catch (const WorkerPause &) {}
    };
    run_turn();
    assert(yields == 1 && sleeps == 0 && uart_writes > (uart_fifo_supported ? 16 : 1));
    assert(uart_reads <= kSerialTxBatchSteps &&
           uart_writes <= kSerialTxBatchSteps * (uart_fifo_supported ? kSerialTxServiceBytes : 1));
    assert(serial_tx_count > 0 && irq_enabled && !spin_depth && !scheduler_disable_depth());

    uart_ready = false;
    auto reads = uart_reads, writes = uart_writes;
    run_turn();
    assert(sleeps == 1 && yields == 1 && uart_reads - reads == 1 && uart_writes == writes);
    uart_ready = true;
    drain();
    assert(transmitted == std::string(kSerialTxRecords * kSerialTxChunkBytes, 'B'));
    assert(console_text == transmitted && !serial_tx_dropped_records && !serial_tx_dropped_bytes);
    reads = uart_reads;
    run_turn();
    assert(sleeps == 2 && yields == 1 && uart_reads == reads);
}

static void test_batch_time_budget()
{
    start_runtime();
    std::string payload(kSerialTxRecordBytes, 'T');
    assert(try_write_serial_fmt("%s", payload.c_str()));
    service_clock_step_ns = kSerialTxBatchBudgetNs / 2;
    assert(as_worker([] { return serial_tx_service_batch(); }));
    assert(uart_reads == 2 && uart_writes == 2 * kSerialTxServiceBytes);
    assert(!sleeps && !yields && irq_enabled && !spin_depth && !scheduler_disable_depth());
    service_clock_step_ns = 1000;
    drain();
    assert(transmitted == payload && console_text == payload);
}

static void test_irq()
{
    start_runtime();
    write_serial_string("outer\n");
    uart_hook = []
    {
        assert(current_task == &worker && irq_enabled && !spin_depth);
        bool saved = irq_enabled;
        irq_enabled = false;
        auto reads = uart_reads;
        write_serial_fmt("irq=%d\n", 9);
        assert(!irq_enabled && uart_reads == reads && !scheduler_disable_depth());
        irq_enabled = saved;
    };
    drain();
    assert(transmitted == "outer\nirq=9\n" && !sleeps && !yields);
    assert(irq_enabled && !spin_depth);
    irq_enabled = false;
    for (size_t i = 0; i < kSerialTxRecords; ++i) write_serial_string("full\n");
    irq_enabled = true;
    auto dropped = serial_tx_dropped_records;
    uart_hook = []
    {
        // A diagnostic recursively emitted by the actual worker cannot wait
        // for its own full FIFO; it must use the bounded producer path.
        assert(current_task == &worker && irq_enabled);
        write_serial_string("worker reentry\n");
    };
    drain();
    assert(serial_tx_dropped_records > dropped && !sleeps && !yields);
}
static void test_abandoned()
{
    start_runtime();
    auto *record = open_abandoned_record('K', kSerialTxRecordBytes);
    assert(!spin_depth && irq_enabled && !scheduler_disable_depth());
    producer.status = DEATH; current_task = &other;
    wait_hook = progress_wait;
    write_serial_string("after\n");
    drain();
    assert(transmitted.find("after\n") == std::string::npos);
    producer.referenced = false;
    drain(); // The worker reclaims the abandoned head without a free hook.
    auto end = transmitted.find("after\n");
    assert(end != std::string::npos && end > kSerialTxRecordBytes);
    assert(transmitted.substr(0, kSerialTxRecordBytes) == std::string(kSerialTxRecordBytes, 'K'));
    assert(transmitted.find("[serial: record truncated]") < end);
    serial_task_quiescent_exit(&producer);
    ::operator delete(record); // Deliberately omit the killed stack's destructor.
}
static void test_quiescent_hook()
{
    start_runtime();
    auto *victim = new thread_control_block{7};
    current_task = victim;
    write_serial_string("completed-before\n");
    auto *first = open_abandoned_record('Z', kSerialTxRecordBytes);
    auto *second = open_abandoned_record('Y', kSerialTxChunkBytes);
    victim->status = DEATH; victim->referenced = false; current_task = &other;
    serial_task_quiescent_exit(victim);
    delete victim; // ASan catches any retained/dereferenced record owner.
    wait_hook = progress_wait;
    write_serial_string("completed-after\n");
    drain();
    assert(transmitted.rfind("completed-before\n", 0) == 0);
    assert(transmitted.find("completed-after\n") != std::string::npos);
    assert(std::count(transmitted.begin(), transmitted.end(), 'Z') == kSerialTxRecordBytes);
    assert(std::count(transmitted.begin(), transmitted.end(), 'Y') == kSerialTxChunkBytes);
    ::operator delete(first);
    ::operator delete(second);
}
static void test_concurrent()
{
    start_runtime(); wait_hook = cooperative_wait;
    std::atomic<unsigned> done{};
    thread_control_block a{4}, b{5};
    auto produce = [&](tcb_t task, char label)
    {
        current_task = task;
        for (unsigned i = 0; i < 100; ++i) write_serial_fmt("<%c:%04u>\n", label, i);
        ++done;
    };
    std::thread first(produce, &a, 'A'), second(produce, &b, 'B');
    current_task = &worker;
    unsigned attempts = 0;
    while (done != 2 || bounded_service())
    {
        bounded_service();
        assert(++attempts < 1000000);
        std::this_thread::yield();
    }
    first.join(); second.join();
    unsigned seen_a = 0, seen_b = 0;
    for (size_t offset = 0; offset < transmitted.size(); offset += 9)
    {
        std::string line = transmitted.substr(offset, 9);
        assert(line.size() == 9 && line[0] == '<' && line[2] == ':' && line[7] == '>' && line[8] == '\n');
        unsigned value = static_cast<unsigned>(std::stoul(line.substr(3, 4)));
        if (line[1] == 'A') assert(value == seen_a++);
        else { assert(line[1] == 'B' && value == seen_b++); }
    }
    assert(seen_a == 100 && seen_b == 100 && !serial_tx_dropped_records && !serial_tx_dropped_bytes);
}
static void test_fatal(bool before_observation)
{
    if (before_observation)
    {
        current_task = &producer;
        uart_ready = false;
        assert(serial_runtime_start());
        write_serial_string("queued bootstrap\n");
        scheduler_start(); // No worker or producer has observed the open gate.
        runtime_phase = true;
    }
    else start_runtime();
    irq_enabled = false; cpu.scheduler_disable_depth = 4;
    unsigned spin_before = spin_depth;
    auto reads = uart_reads, writes = uart_writes;
    spin_lock(&serial_tx_owner_lock);
    spin_lock(&serial_tx_lock);
    spin_before = spin_depth;
    scheduler_stop();
    assert(!scheduler_global_enabled() && !irq_enabled && scheduler_disable_depth() == 4 && spin_depth == spin_before);
    assert(uart_reads == reads && uart_writes == writes); // Notification is pure publication.
    // A GUI diagnostic in fatal context must not enter interrupted queue locks
    // or use the ordinary panic API's bounded raw UART fallback.
    assert(!try_write_serial_fmt("fatal GUI diagnostic\n"));
    assert(spin_depth == spin_before && uart_reads == reads && uart_writes == writes);
    emergency_phase = true; uart_ready = true;
    auto console_before = console_text;
    auto observed_before = observed.size();
    auto flushes_before = observer_flushes;
    write_serial_fmt("fatal=%d\n", 5);
    assert(transmitted.find("fatal=5\n") != std::string::npos);
    assert(!irq_enabled && scheduler_disable_depth() == 4 && spin_depth == spin_before);
    uart_ready = false;
    reads = uart_reads;
    write_serial_string("stalled panic stays bounded\n");
    assert(uart_reads - reads < 1000000 && !irq_enabled && scheduler_disable_depth() == 4);
    assert(console_text == console_before && observed.size() == observed_before && observer_flushes == flushes_before);
    spin_unlock(&serial_tx_lock);
    spin_unlock(&serial_tx_owner_lock);
    assert(!spin_depth && !irq_enabled && scheduler_disable_depth() == 4);
}
static void test_bootstrap_reentry()
{
    current_task = &producer;
    assert(serial_runtime_start() && created_workers == 1);
    assert(!scheduler_global_enabled());
    irq_enabled = false;
    observer_hook = [](const char *)
    {
        assert(!irq_enabled && !spin_depth && !scheduler_global_enabled());
        auto reads = uart_reads;
        write_serial_fmt("nested bootstrap=%u\n", 1u);
        assert(!irq_enabled && uart_reads == reads && !scheduler_global_enabled());
    };
    write_serial_string("outer bootstrap\n");
    drain();
    assert(transmitted == "outer bootstrap\nnested bootstrap=1\n");
    assert(console_text == transmitted && !sleeps && !yields && !serial_tx_emergency);
    assert(!irq_enabled && !scheduler_global_enabled() && !spin_depth);
}

static void test_edition_and_xapi()
{
    check_capture = true;
    uart_ready = serial_uart_enabled;
    write_serial('>');
    write_serial_string("boot\n");
    assert(transmitted == (serial_uart_enabled ? ">boot\n" : ""));
    if (!serial_uart_enabled) assert(!uart_reads);
    assert(console_text == "boot\n" && file_capture == ">boot\n" && crash_capture == file_capture);

    start_runtime();
    uart_ready = true;
    write_serial_string("xj380$ ");
    write_serial_fmt("ordinary=%d\n", 42);
    assert(try_write_serial_fmt("try\n"));
    drain();
    const std::string ordinary = "xj380$ ordinary=42\ntry\n";
    assert(transmitted == (serial_uart_enabled ? ordinary : ""));
    assert(console_text == ordinary);
    assert(file_capture == ">boot\n" + ordinary && crash_capture == file_capture);

    const std::string payload = "[%s] \t\r\n" + std::string(4000, 'x') + "xj380$ ";
    wait_hook = progress_wait;
    write_serial_xapi(payload.c_str());
    drain();
    assert(transmitted == (serial_uart_enabled ? ordinary + payload : payload));
    assert(console_text == ordinary);
    assert(file_capture == ">boot\n" + ordinary && crash_capture == file_capture);

    const auto reads = uart_reads;
    scheduler_stop();
    emergency_phase = true;
    write_serial_string("panic\n");
    if (!serial_uart_enabled)
        assert(uart_reads == reads && transmitted == payload);
    else
        assert(transmitted == ordinary + payload + "panic\n");
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    std::string scenario = argv[1];
    uart_fifo_supported = scenario != "no-fifo" && scenario != "batch-no-fifo";
    init_transport();
    if (scenario == "boot") test_boot();
    else if (scenario == "runtime") test_runtime();
    else if (scenario == "formatter") test_formatter();
    else if (scenario == "prompt") test_prompt();
    else if (scenario == "capacity") test_capacity();
    else if (scenario == "nonblocking") test_nonblocking();
    else if (scenario == "nonblocking-truncation") test_nonblocking_truncation();
    else if (scenario == "nonblocking-boot") test_nonblocking_boot();
    else if (scenario == "nonblocking-log") test_nonblocking_log();
    else if (scenario == "batch") test_batch_service();
    else if (scenario == "batch-no-fifo") test_batch_service();
    else if (scenario == "batch-time-budget") test_batch_time_budget();
    else if (scenario == "irq") test_irq();
    else if (scenario == "abandoned") test_abandoned();
    else if (scenario == "concurrent") test_concurrent();
    else if (scenario == "quiescent-hook") test_quiescent_hook();
    else if (scenario == "fatal") test_fatal(false);
    else if (scenario == "fatal-before-observation") test_fatal(true);
    else if (scenario == "bootstrap-reentry") test_bootstrap_reentry();
    else if (scenario == "edition-xapi") test_edition_and_xapi();
    else if (scenario == "no-fifo") test_runtime();
    else assert(false);
    std::printf("serial transport %s: PASS\n", argv[1]);
}
