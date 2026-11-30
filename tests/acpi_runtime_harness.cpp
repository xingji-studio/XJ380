// SPDX-License-Identifier: Apache-2.0
#include <acpi/runtime.h>
#include <uacpi/acpi.h>
#include <uacpi/kernel_api.h>
#include <uacpi/uacpi.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

thread_local uint64_t           test_flags = 0x202;
static std::atomic<bool>        stopping;
static std::vector<std::thread> threads;
static std::mutex               io_lock;
static std::string              serial_log;
static uint32_t                 ports[65536]{};
static uint8_t                  ec_memory[256]{};
static uint8_t                  command, address, phase, busy, output;
static unsigned                 reads, writes, global_checks;
static bool                     timeout_ec, ec_query_pending;
alignas(64) static acpi_facs facs{};
struct Stop
{
};

uint64_t nanoTime()
{
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void test_cli()
{
    test_flags &= ~0x200ULL;
}
void test_restore_flags(uint64_t flags)
{
    test_flags = flags;
}
void *get_current_task()
{
    return &test_flags;
}
bool scheduler_is_enabled()
{
    return true;
}

void scheduler_sleep_ns(uint64_t ns)
{
    assert(test_flags & 0x200);
    if (stopping.load()) throw Stop{};
    std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
}

size_t create_kernel_thread(void *entry, void *argument, char *, void *)
{
    threads.emplace_back([entry, argument] {
        try
        {
            ((void (*)(void *))entry)(argument);
        } catch (const Stop &)
        {
        }
    });
    return threads.size();
}

void write_serial_string(const char *text)
{
    std::lock_guard<std::mutex> lock(io_lock);
    serial_log += text;
    fputs(text, stdout);
    fflush(stdout);
}

int write_serial_fmt(const char *format, ...)
{
    char    buffer[2048];
    va_list args;
    va_start(args, format);
    int length = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    write_serial_string(buffer);
    return length;
}

static void firmware_lock_owned()
{
    assert(__atomic_load_n(&facs.global_lock, __ATOMIC_ACQUIRE) & 2);
    ++global_checks;
}

uint8_t inb(uint16_t port)
{
    std::lock_guard<std::mutex> lock(io_lock);
    if (port == 0x66)
    {
        if (timeout_ec) return 2;
        if (busy)
        {
            --busy;
            return 2;
        }
        return (output ? 1 : 0) | (ec_query_pending ? 0x20 : 0);
    }
    if (port == 0x62)
    {
        firmware_lock_owned();
        assert(output);
        output = 0;
        ++reads;
        return command == 0x84 ? 0x42 : ec_memory[address];
    }
    return (uint8_t)ports[port];
}

uint16_t inw(uint16_t port)
{
    std::lock_guard<std::mutex> lock(io_lock);
    return (uint16_t)ports[port];
}

uint32_t inl(uint16_t port)
{
    std::lock_guard<std::mutex> lock(io_lock);
    return ports[port];
}

void outb(uint16_t port, uint8_t value)
{
    std::lock_guard<std::mutex> lock(io_lock);
    if (port == 0x66)
    {
        firmware_lock_owned();
        assert(!busy && (value == 0x80 || value == 0x81 || value == 0x84));
        command = value;
        phase   = 0;
        busy    = 2;
        if (value == 0x84)
        {
            output           = 1;
            ec_query_pending = false;
        }
        return;
    }
    if (port == 0x62)
    {
        firmware_lock_owned();
        assert(!busy);
        if (!phase++)
        {
            address = value;
            if (command == 0x80) output = 1;
        }
        else
        {
            assert(command == 0x81);
            ec_memory[address] = value;
            ++writes;
        }
        busy = 2;
        return;
    }
    ports[port] = value;
}

void outw(uint16_t port, uint16_t value)
{
    std::lock_guard<std::mutex> lock(io_lock);
    if (port == 0x1000)
        ports[port] &= ~value;
    else
        ports[port] = value;
}

void outl(uint16_t port, uint32_t value)
{
    std::lock_guard<std::mutex> lock(io_lock);
    ports[port] = value;
}

static std::vector<uint8_t> read_file(const char *path)
{
    std::ifstream stream(path, std::ios::binary);
    assert(stream.good());
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

static void checksum(void *table, size_t bytes, size_t offset)
{
    auto *data   = (uint8_t *)table;
    data[offset] = 0;
    unsigned sum = 0;
    for (size_t i = 0; i != bytes; ++i)
        sum += data[i];
    data[offset] = (uint8_t)-sum;
}

static void sdt(void *table, size_t bytes, const char *signature)
{
    auto *header = (acpi_sdt_hdr *)table;
    memcpy(header->signature, signature, 4);
    header->length   = bytes;
    header->revision = 6;
    memcpy(header->oemid, "XJ380 ", 6);
    checksum(table, bytes, offsetof(acpi_sdt_hdr, checksum));
}

int main(int argc, char **argv)
{
    assert(argc == 4);
    std::string scenario = argv[3];
    auto        dsdt     = read_file(argv[1]);
    auto        ssdt     = read_file(argv[2]);
    memcpy(facs.signature, "FACS", 4);
    facs.length  = sizeof(facs);
    facs.version = 2;
    acpi_fadt fadt{};
    fadt.x_dsdt          = (uintptr_t)dsdt.data();
    fadt.x_firmware_ctrl = (uintptr_t)&facs;
    fadt.pm1a_evt_blk    = 0x1000;
    fadt.pm1a_cnt_blk    = 0x1004;
    fadt.pm1_evt_len     = 4;
    fadt.pm1_cnt_len     = 2;
    fadt.sci_int         = 9;
    sdt(&fadt, sizeof(fadt), "FACP");
    std::vector<uint8_t> ecdt(sizeof(acpi_ecdt) + sizeof("\\_SB.EC0"));
    auto                *ec = (acpi_ecdt *)ecdt.data();
    ec->ec_data             = {1, 8, 0, 1, 0x62};
    ec->ec_control          = {1, 8, 0, 1, 0x66};
    memcpy(ec->ec_id, "\\_SB.EC0", sizeof("\\_SB.EC0"));
    sdt(ec, ecdt.size(), "ECDT");
    unsigned             entries = scenario == "ecdt" ? 3 : 2;
    std::vector<uint8_t> xsdt(sizeof(acpi_sdt_hdr) + entries * sizeof(uint64_t));
    uint64_t             addresses[] = {(uintptr_t)&fadt, (uintptr_t)ssdt.data(), (uintptr_t)ec};
    memcpy(xsdt.data() + sizeof(acpi_sdt_hdr), addresses, entries * 8);
    sdt(xsdt.data(), xsdt.size(), "XSDT");
    acpi_rsdp rsdp{};
    memcpy(rsdp.signature, "RSD PTR ", 8);
    rsdp.revision  = 2;
    rsdp.length    = sizeof(rsdp);
    rsdp.xsdt_addr = (uintptr_t)xsdt.data();
    checksum(&rsdp, 20, offsetof(acpi_rsdp, checksum));
    checksum(&rsdp, sizeof(rsdp), offsetof(acpi_rsdp, extended_checksum));
    BOOT_CONFIG boot{};
    boot.FADT        = (uintptr_t)&fadt;
    boot.acpi_rsdp   = (uintptr_t)&rsdp;
    boot.boot_flags  = BOOT_FLAG_ACPI_ROOT;
    ports[0x1004]    = 1; // Firmware has already enabled ACPI mode.
    ec_memory[0x21]  = scenario == "pts-failure" ? 0 : 0x5A;
    timeout_ec       = scenario == "ec-timeout";
    ec_query_pending = scenario == "query";
    if (scenario == "old-loader") boot.boot_flags = 0;
    acpi_runtime_start(&boot);
    if (scenario == "query")
    {
        bool delivered = false;
        for (unsigned i = 0; i != 2000; ++i)
        {
            {
                std::lock_guard<std::mutex> lock(io_lock);
                delivered = ports[0x700] == 0x42;
            }
            if (delivered) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(delivered);
    }
    uint16_t a = 0, b = 0;
    auto     prepared = acpi_runtime_prepare_s5(&a, &b);
    if (scenario == "old-loader")
        assert(prepared == AcpiSleepPreparation::Unavailable && threads.empty());
    else if (scenario == "pts-failure" || scenario == "ec-timeout")
    {
        assert(prepared == AcpiSleepPreparation::Failed);
        assert(acpi_runtime_prepare_s5(&a, &b) == AcpiSleepPreparation::Failed);
        uint64_t count = 0;
        assert(uacpi_eval_simple_integer(nullptr, "PCNT", &count) == UACPI_STATUS_OK && count == 1);
        if (scenario == "ec-timeout") assert(ports[0x700] != 0x55 && !writes);
    }
    else
    {
        assert(prepared == AcpiSleepPreparation::Ready && a == 5 << 10 && b == 6 << 10);
        assert(ports[0x700] == 0x55 && ec_memory[0x20] == 0xA5 && reads && writes && global_checks);
        uint64_t count = 0;
        assert(uacpi_eval_simple_integer(nullptr, "PCNT", &count) == UACPI_STATUS_OK && count == 1);
        assert(acpi_runtime_prepare_s5(&a, &b) == AcpiSleepPreparation::Ready);
        assert(uacpi_eval_simple_integer(nullptr, "PCNT", &count) == UACPI_STATUS_OK && count == 1);
    }
    if (scenario != "old-loader") uacpi_state_reset();
    stopping = true;
    for (auto &thread : threads)
        thread.join();
    puts(serial_log.c_str());
    printf("Scenario %s passed.\n", scenario.c_str());
}
