#include "../include/graphics/perf_abi.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <xguiapi.h>
#include <xtuiapi.h>

namespace {
HDLE                 panel;
unsigned             requested;
bool                 closing;
GraphicsPerfSnapshot last{};
char                 last_case[24] = "尚未运行";
char                 result_path[128];

void receive(UINT64 type, UINT64, UINT64 low)
{
    if (type == MSG_CLOSE) __atomic_store_n(&closing, true, __ATOMIC_RELEASE);
    if (type != MSG_CHAR) return;
    unsigned key = unsigned(low & 0xffU);
    if (key >= 'a' && key <= 'z') key -= 'a' - 'A';
    if (key == 'F' || key == 'O' || key == 'M' || key == 'D') __atomic_store_n(&requested, key, __ATOMIC_RELEASE);
}

void text(HDLE window, int x, int y, const char *value, uint32_t color = 0x202b3affU)
{
    xapi_DrawTextTop(window, x, y, const_cast<char *>(value), 13, color);
}

void milliseconds(uint64_t ns, char *buffer, size_t bytes)
{
    snprintf(buffer, bytes, "%llu.%02llu", (unsigned long long)(ns / 1000000), (unsigned long long)(ns / 10000 % 100));
}

void row(const GraphicsPerfSnapshot &snapshot, unsigned i, char *buffer, size_t bytes)
{
    const auto &s = snapshot.stages[i];
    char        average[24], maximum[24], percentile[24];
    milliseconds(s.count ? s.total_ns / s.count : 0, average, sizeof(average));
    milliseconds(s.max_ns, maximum, sizeof(maximum));
    const uint64_t p95 = graphics_perf_p95_ns(&s);
    if (p95 == GRAPHICS_PERF_OVERFLOW_NS)
        strcpy(percentile, ">256");
    else
        milliseconds(p95, percentile, sizeof(percentile));
    snprintf(buffer, bytes, "%-18s %5llu %9s %9s %9s %8llu %3llu/%llu", graphics_perf_stage_name(i),
             (unsigned long long)s.count, average, percentile, maximum, (unsigned long long)(s.bytes / 1024),
             (unsigned long long)s.failures, (unsigned long long)(s.started - s.count));
}

void show(const char *status)
{
    const INT64 paint  = xapi_BeginPaint(panel, 940, 620);
    const HDLE  target = paint >= 0 ? HDLE(paint) : panel;
    xapi_DrawRect(target, 0, 0, 939, 619, 0xf2f5faffU, true);
    text(target, 18, 12, "图形性能诊断：F 全屏刷新 / O 反复开窗 / M 固定移动 / D 手动拖动 15 秒");
    text(target, 18, 38, status, 0x245cb5ffU);
    char buffer[220];
    snprintf(buffer, sizeof(buffer), "%s  屏幕 %ux%u  PCI %04x:%04x  caps=%llx  GPU/CPU 命令=%llu/%llu", last_case,
             last.width, last.height, last.vendor, last.device, (unsigned long long)last.capabilities,
             (unsigned long long)last.device_commands, (unsigned long long)last.cpu_commands);
    text(target, 18, 66, buffer);
    text(target, 18, 96, "阶段                 次数     平均ms   P95上界ms   最大ms    KiB   失败/未完成");
    for (unsigned i = 0; i < GFXPERF_STAGE_COUNT; ++i)
    {
        row(last, i, buffer, sizeof(buffer));
        text(target, 18, 122 + int(i) * 23, buffer);
    }
    text(target, 18, 526, "耗时含调度等待；各阶段有包含关系，不能相加；Fence 完成不等于屏幕扫描完成。");
    text(target, 18, 552, "默认自动运行全屏测试。测试期间不打印逐帧日志，结束后可直接拍下本窗口。");
    text(target, 18, 578,
         result_path[0] ? result_path : "结果同时输出至右下角调试框，日志保存在 /tmp/gfxperf-用例.txt");
    if (paint >= 0)
        xapi_EndPaint(panel, HDLE(paint));
    else
        xapi_RefreshWindow(panel);
}

bool read_snapshot(int fd, GraphicsPerfSnapshot *snapshot)
{
    return read(fd, snapshot, sizeof(*snapshot)) == sizeof(*snapshot) &&
           snapshot->abi_version == GRAPHICS_PERF_ABI_VERSION && snapshot->struct_size == sizeof(*snapshot);
}

void pause(unsigned milliseconds)
{
    for (unsigned waited = 0; waited < milliseconds && !__atomic_load_n(&closing, __ATOMIC_ACQUIRE); waited += 20)
        xapi_Sleep(20);
}

bool paint_pattern(HDLE window, unsigned sequence)
{
    UINT64 width{}, height{};
    xapi_GetWindowSize(window, &width, &height);
    if (!width || !height || width > 8192 || height > 8192) return false;
    const INT64 paint = xapi_BeginPaint(window, width, height);
    if (paint < 0) return false;
    const HDLE     surface = HDLE(paint);
    const uint32_t base    = sequence & 1 ? 0x285c9affU : 0x914329ffU;
    xapi_DrawRect(surface, 0, 0, width - 1, height - 1, base, true);
    for (unsigned i = 0; i < 8; ++i)
    {
        const unsigned left = unsigned(width) * i / 8, right = unsigned(width) * (i + 1) / 8;
        if (right > left)
            xapi_DrawRect(surface, left, height / 3, right - 1, height * 2 / 3,
                          ((i * 31U) << 24) | ((255 - i * 29U) << 16) | (sequence & 1 ? 0x8090U : 0xc0ffU), true);
    }
    text(surface, 32, 32, "全屏刷新诊断：画面应完整切换，无旧像素和残影。请等待测试结束。", 0xffffffffU);
    return xapi_EndPaint(window, surface) == 0;
}

bool settle(int fd, unsigned minimum_ms)
{
    pause(minimum_ms);
    const UINT64 deadline = xapi_GetTimeNano() + 3000000000ULL;
    do
    {
        GraphicsPerfSnapshot snapshot{};
        if (!read_snapshot(fd, &snapshot)) return false;
        bool           pending  = false;
        const unsigned stages[] = {GFXPERF_COMPOSE, GFXPERF_RENDER_FENCE, GFXPERF_PRESENT_FENCE};
        for (unsigned i : stages)
            pending = pending || snapshot.stages[i].started != snapshot.stages[i].count;
        if (!pending) return true;
        pause(20);
    } while (!__atomic_load_n(&closing, __ATOMIC_ACQUIRE) && xapi_GetTimeNano() < deadline);
    return false;
}

bool move(HDLE window, int x, int y, unsigned duration)
{
    XAnimDesc desc{};
    desc.size        = sizeof(desc);
    desc.version     = XANIM_ABI_VERSION;
    desc.target      = XANIM_TARGET_WINDOW_POSITION;
    desc.window      = window;
    desc.flags       = XANIM_FROM_CURRENT;
    desc.duration_ms = duration;
    desc.curve.id    = XANIM_LINEAR;
    desc.value_count = 2;
    desc.to[0]       = x;
    desc.to[1]       = y;
    XAnimHandle handle{};
    if (xapi_AnimationStart(&desc, &handle) < 0) return false;
    const UINT64 deadline = xapi_GetTimeNano() + (UINT64(duration) + 4000) * 1000000ULL;
    bool         done     = false;
    do
    {
        XAnimSnapshot snapshot{};
        snapshot.size    = sizeof(snapshot);
        snapshot.version = XANIM_ABI_VERSION;
        if (xapi_AnimationQuery(handle, &snapshot) < 0) break;
        if (snapshot.state == XANIM_COMPLETED)
        {
            done = true;
            break;
        }
        if (snapshot.state == XANIM_CANCELLED) break;
        pause(20);
    } while (!__atomic_load_n(&closing, __ATOMIC_ACQUIRE) && xapi_GetTimeNano() < deadline);
    if (!done) xapi_AnimationControl(handle, XANIM_CANCEL);
    xapi_AnimationRelease(handle);
    return done;
}

void report(const char *name, bool success)
{
    snprintf(result_path, sizeof(result_path), "/tmp/gfxperf-%s.txt", name);
    const int output = open(result_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    auto      line   = [&](const char *value) {
        xapi_OutputSerial(const_cast<char *>(value));
        if (output >= 0) write(output, value, strlen(value));
        // Collection has stopped. Pace the final report so its records fit
        // the bounded serial queue even on a slow UART or an emulated CPU.
        xapi_Sleep(80);
    };
    char buffer[240];
    snprintf(buffer, sizeof(buffer),
             "GFXPERF case=%s status=%s session=%llu size=%ux%u pci=%04x:%04x caps=%llx device=%llu cpu=%llu\n", name,
             success ? "DONE" : "INCOMPLETE", (unsigned long long)last.session, last.width, last.height, last.vendor,
             last.device, (unsigned long long)last.capabilities, (unsigned long long)last.device_commands,
             (unsigned long long)last.cpu_commands);
    line(buffer);
    line("stage samples avg_ms p95_upper_ms max_ms KiB failure/unfinished\n");
    for (unsigned i = 0; i < GFXPERF_STAGE_COUNT; ++i)
    {
        row(last, i, buffer, sizeof(buffer) - 2);
        strcat(buffer, "\n");
        line(buffer);
    }
    line("GFXPERF END: nested wall times; histogram P95; completion is not photon latency.\n");
    if (output >= 0)
        close(output);
    else
        snprintf(result_path, sizeof(result_path), "日志文件写入失败；结果仍可在本窗口和调试框查看。");
}

bool run(unsigned scenario, bool smoke)
{
    const char *name = scenario == 'F' ? "full" : scenario == 'O' ? "open" : scenario == 'M' ? "move" : "drag";
    strcpy(last_case, name);
    show(scenario == 'D' ? "即将记录手动操作：拖动本窗口，15 秒后自动停止。"
                         : "正在测试，请等待结果；按关闭可提前结束。");
    pause(600);
    const int fd = open("/dev/gfxperf", O_RDWR);
    if (fd < 0 || write(fd, "start\n", 6) != 6)
    {
        if (fd >= 0) close(fd);
        show("无法开始采样：请确认系统已更新，且没有另一个诊断任务。稍后可按 F 重试。");
        return false;
    }
    bool success = true;
    if (scenario == 'D')
        pause(smoke ? 500 : 15000);
    else
    {
        const unsigned count = smoke ? 2 : scenario == 'O' ? 5 : scenario == 'M' ? 4 : 8;
        HDLE           window{};
        for (unsigned i = 0; i < count && !__atomic_load_n(&closing, __ATOMIC_ACQUIRE); ++i)
        {
            if (!window)
            {
                XWINDOW desc{640, 400, const_cast<char *>("图形刷新测试"),
                             UINT8(scenario == 'F' ? XWIN_FULL_SCR : XWIN_NORMAL | XWIN_CLIENT_CLOSE_REQUEST)};
                xapi_CreateWindow(&window, &desc);
                if (!window)
                {
                    success = false;
                    break;
                }
                SetMsgPrcor(window, receive);
            }
            if (scenario != 'M' || !i) success = paint_pattern(window, i) && success;
            if (scenario == 'M')
                success = move(window, i & 1 ? 280 : 48, i & 1 ? 160 : 64, smoke ? 250 : 800) && success;
            if (!settle(fd, smoke ? 250 : 800)) success = false;
            if (scenario == 'O')
            {
                xapi_CloseWindow(window);
                window = 0;
                pause(smoke ? 150 : 500);
            }
        }
        if (window) xapi_CloseWindow(window);
    }
    if (!settle(fd, smoke ? 500 : 1000)) success = false;
    if (write(fd, "stop\n", 5) != 5) success = false;
    if (!read_snapshot(fd, &last)) success = false;
    close(fd);
    if (__atomic_load_n(&closing, __ATOMIC_ACQUIRE)) success = false;
    report(name, success);
    show(success ? "测试完成。可拍下本窗口；按 F/O/M/D 运行其他用例。"
                 : "测试未完整结束。请保留结果与调试日志，稍后可重试。");
    return success;
}
} // namespace

extern "C" int main(int argc, char **argv, char **)
{
    bool     smoke    = false;
    unsigned scenario = 'F';
    for (int i = 1; i < argc; ++i)
    {
        if (!strcmp(argv[i], "--smoke"))
            smoke = true;
        else if (!strcmp(argv[i], "--open"))
            scenario = 'O';
        else if (!strcmp(argv[i], "--move"))
            scenario = 'M';
        else if (!strcmp(argv[i], "--drag"))
            scenario = 'D';
    }
    XWINDOW desc{940, 620, const_cast<char *>("图形性能测试 GFXPERF"), XWIN_NORMAL | XWIN_CLIENT_CLOSE_REQUEST};
    xapi_CreateWindow(&panel, &desc);
    if (!panel) return 1;
    SetMsgPrcor(panel, receive);
    const bool success = run(scenario, smoke);
    if (smoke)
    {
        xapi_OutputSerial(const_cast<char *>(success ? "GFXPERF SMOKE PASS\n" : "GFXPERF SMOKE FAIL\n"));
        xapi_CloseWindow(panel);
        return success ? 0 : 1;
    }
    while (!__atomic_load_n(&closing, __ATOMIC_ACQUIRE))
    {
        const unsigned next = __atomic_exchange_n(&requested, 0U, __ATOMIC_ACQ_REL);
        if (next) run(next, false);
        xapi_Sleep(20);
    }
    xapi_CloseWindow(panel);
    return 0;
}
