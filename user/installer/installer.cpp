#include <xtext_layout.h>
// SPDX-License-Identifier: Apache-2.0
// Original native installer UI. Window callbacks only enqueue input; the main
// user TCB owns all versioned service requests and opaque handles.
#include <krlibc.h>
#include <x3api.h>
#include <xj380_i18n.h>
#include <installer_native.h>
#include "native_events.h"
#include "native_model.h"

namespace
{
constexpr UINT32 background = 0x0B3D91FF;
constexpr UINT32 panel = 0xF7FBFFFF;
constexpr UINT32 border = 0x9CC7F4FF;
constexpr UINT32 text = 0x102A43FF;
constexpr UINT32 muted = 0x526A83FF;
constexpr UINT32 white = 0xFFFFFFFF;
constexpr UINT32 blue = 0x136FDCFF;
constexpr UINT32 gray = 0x94A3B8FF;
constexpr UINT32 red = 0xD64545FF;
constexpr UINT32 green = 0x1EAD63FF;

enum Page { Home, Confirm, Progress };
HDLE window_handle;
UINT64 width = 1024, height = 700;
int language = XJ380_LANGUAGE_ZH_CN;
Page page = Home;
unsigned first_row;
bool dirty = true, leave_requested;
unsigned long long display_frame;
installer_ui::InputQueue inputs;
installer_ui::NativeModel model;
char notice[192];
unsigned poll_ticks;

char *tr(const char *zh, const char *en) { return xj380_tr_lang(language, zh, en); }

bool inside(UINT64 x, UINT64 y, int left, int top, int right, int bottom)
{
    return left >= 0 && top >= 0 && x >= (UINT64)left && y >= (UINT64)top &&
           x <= (UINT64)right && y <= (UINT64)bottom;
}

void label(int x, int y, const char *value, UINT32 color = text)
{
    xapi_DrawMonoTextTop(window_handle, x, y, (char *)value, color);
}

void rect(int left, int top, int right, int bottom, UINT32 color)
{
    xapi_DrawRect(window_handle, left, top, right, bottom, color, true);
}

void button(int left, int top, int right, int bottom, const char *value, bool enabled = true)
{
    rect(left, top, right, bottom, enabled ? blue : gray);
    const XTextMetrics metrics = xtext_metrics(XTEXT_FONT_MONO, 10, value);
    const int label_width = metrics.ink_right - metrics.ink_left;
    const int x = left + (right - left + 1 - label_width) / 2;
    const XTextStyle style = xtext_style(XTEXT_FONT_MONO, 10, XTEXT_ANCHOR_REFERENCE);
    const XTextRect clip = {left, top, right - left + 1, bottom - top + 1};
    xapi_DrawTextEx(window_handle, x, xtext_reference_y(top, clip.height, XTEXT_FONT_MONO, 10),
                   value, &style, white, &clip);
}

void set_notice(const char *value)
{
    snprintf(notice, sizeof(notice), "%s", value);
    dirty = true;
}

bool authorize()
{
    UserPermisson permissions = {};
    unsigned required = user_type_permission_mask(XUT_Admin);
    if (xapi_GetCurrentPermissions(&permissions) == 0 &&
        (user_permission_mask(permissions) & required) == required) return true;
    if (xapi_LiftPermissions(XUT_Admin) == 0) return true;
    set_notice(tr("未获得 Admin 权限；没有提交安装请求。", "Admin access was denied; no install was submitted."));
    return false;
}

void bytes_text(xj_inst_native_u64 bytes, char *output, unsigned capacity)
{
    const xj_inst_native_u64 gib = 1024ULL * 1024 * 1024;
    if (bytes >= gib)
        snprintf(output, capacity, "%llu.%llu GiB", (unsigned long long)(bytes / gib),
                 (unsigned long long)((bytes % gib) * 10 / gib));
    else snprintf(output, capacity, "%llu MiB", (unsigned long long)(bytes / (1024 * 1024)));
}

bool small_window() { return width < 640 || height < 480; }
int left_width() { return (int)width * 55 / 100 - 32; }
unsigned visible_rows()
{
    unsigned rows = height > 330 ? (unsigned)(height - 330) / 52 : 1;
    return rows > 8 ? 8 : rows ? rows : 1;
}

void refresh_targets()
{
    if (model.has_job()) return;
    first_row = 0;
    notice[0] = 0;
    if (model.refresh_info() < 0) { dirty = true; return; }
    if (!model.ready()) { dirty = true; return; }
    if (!authorize()) return;
    model.enumerate();
    dirty = true;
}

void header(const char *subtitle)
{
    rect(0, 0, (int)width - 1, (int)height - 1, background);
    rect(0, 0, (int)width - 1, 92, 0x0F5FB8FF);
    label(24, 20, tr("XJ380 安装程序", "XJ380 Installer"), white);
    label(24, 56, subtitle, 0xE7F3FFFF);
    button((int)width - 292, 20, (int)width - 202, 60, "中文");
    button((int)width - 192, 20, (int)width - 102, 60, "English");
    button((int)width - 92, 20, (int)width - 16, 60, tr("关闭", "Close"));
}

void footer()
{
    if (notice[0]) label(24, (int)height - 94, notice, 0xFFE3ADFF);
    else if (page == Home)
        label(24, (int)height - 94, tr("方向键选择；Enter 核对；F2 语言；F5 刷新。",
                                      "Arrows: select; Enter: review; F2: language; F5: refresh."), white);
    else if (page == Confirm)
        label(24, (int)height - 94, tr("Esc 返回；F8 确认清空所选磁盘并安装。",
                                      "Esc: back; F8: erase the selected disk and install."), white);
    else if (model.succeeded())
        label(24, (int)height - 94, tr("F12 关闭计算机。", "F12: shut down."), white);
    if (model.error)
    {
        char value[96];
        snprintf(value, sizeof(value), "%s %lld", tr("服务状态:", "Service status:"), (long long)model.error);
        label(24, (int)height - 120, value, 0xFFE3ADFF);
    }
}

void unavailable()
{
    if (!model.have_info)
    {
        label(44, 158, tr("当前系统未提供可用的原生安装会话。", "No native installer session is available."), red);
        label(44, 198, tr("没有调用旧安装写入路径。", "No legacy installation write path was invoked."), muted);
    }
    else if (model.info.filesystem != XJ_INST_NATIVE_FILESYSTEM_EXT4 ||
             !(model.info.flags & XJ_INST_NATIVE_INFO_EXT4))
    {
        label(44, 158, tr("当前介质不支持新的 ext4 安装路径。", "This media does not support native ext4 installation."), red);
        label(44, 198, tr("请使用支持 ext4 的安装介质；旧 FAT32 写入不会被启用。",
                         "Use ext4 installation media. Legacy FAT32 writes remain disabled."), muted);
    }
    else
    {
        label(44, 158, tr("启动验证或安装配置尚未就绪，磁盘写入已禁用。",
                         "Boot validation or the installation profile is not ready; writes are disabled."), red);
    }
}

void draw_home()
{
    header(tr("全新安装：选择主分区文件系统", "Fresh installation: choose the system filesystem"));
    rect(24, 112, (int)width - 24, (int)height - 142, panel);
    if (!model.ready()) unavailable();
    else
    {
        int left = left_width();
        label(40, 128, tr("选择将被清空的目标硬盘", "Choose the target disk to erase"));
        unsigned rows = visible_rows();
        for (unsigned row = 0; row < rows && first_row + row < model.targets.count; ++row)
        {
            unsigned index = first_row + row;
            const auto &target = model.targets.targets[index];
            int y = 164 + (int)row * 52;
            rect(40, y, left, y + 44, model.selected == (int)index ? 0xD7EAFFFF : 0xEDF4FBFF);
            char capacity[48], value[160];
            bytes_text(target.bytes, capacity, sizeof(capacity));
            snprintf(value, sizeof(value), "%s  %s", target.name, capacity);
            label(50, y + 12, value);
        }
        if (!model.targets.count)
            label(44, 176, tr("没有通过检查的可安装目标。", "No eligible installation target was found."), muted);
        int x = left + 24;
        label(x, 132, tr("全新安装完整安装包", "Fresh install of the complete package"), blue);
        label(x, 166, tr("主分区文件系统 (F3 切换)", "System filesystem (F3 to switch)"));
        button(x, 198, x + 108, 236,
               model.filesystem == XJ_INST_NATIVE_FILESYSTEM_EXT4 ? "[ext4]" : "ext4",
               model.supports_filesystem(XJ_INST_NATIVE_FILESYSTEM_EXT4));
        button(x + 120, 198, x + 232, 236,
               model.filesystem == XJ_INST_NATIVE_FILESYSTEM_FAT32 ? "[FAT32]" : "FAT32",
               model.supports_filesystem(XJ_INST_NATIVE_FILESYSTEM_FAT32));
        label(x, 250, tr("UEFI 引导分区: FAT32", "UEFI boot partition: FAT32"));
        if (height >= 600)
        {
            label(x, 290, tr("目标语言保持安装包设置。", "Keep the package's target language."));
            label(x, 330, tr("全新安装；会删除原有用户和文件。", "Fresh install; existing users and files are erased."), muted);
            label(x, 370, tr("开始前将复核容量和磁盘状态。", "Capacity and disk state are rechecked at start."), muted);
        }
        int controls = (int)height - 194;
        button(40, controls, 124, controls + 36, tr("上页", "Prev"), first_row != 0);
        button(136, controls, 220, controls + 36, tr("下页", "Next"), first_row + rows < model.targets.count);
        char count[80];
        snprintf(count, sizeof(count), "%u %s", model.targets.count, tr("个候选目标", "eligible targets"));
        label(238, controls + 8, count, muted);
    }
    button(24, (int)height - 60, 174, (int)height - 20, tr("刷新目标", "Refresh targets"));
    button((int)width - 210, (int)height - 60, (int)width - 24, (int)height - 20,
           tr("下一步 (Enter)", "Review (Enter)"), model.can_confirm());
    footer();
}

void draw_confirm()
{
    header(tr("请核对目标；确认后将清空整块硬盘。", "Verify the target; confirmation erases the entire disk."));
    rect(24, 112, (int)width - 24, (int)height - 142, panel);
    if (model.can_confirm())
    {
        const auto &target = model.targets.targets[model.selected];
        char capacity[48], value[192];
        bytes_text(target.bytes, capacity, sizeof(capacity));
        snprintf(value, sizeof(value), "%s: %s  %s", tr("目标", "Target"), target.name, capacity);
        label(44, 148, value, blue);
        label(44, 202, tr("此目标上的全部分区和现有数据都会被删除。",
                         "All partitions and existing data on this target will be removed."), red);
        snprintf(value, sizeof(value), "%s: %s   /   %s: FAT32",
                 tr("主分区", "System partition"),
                 model.filesystem == XJ_INST_NATIVE_FILESYSTEM_FAT32 ? "FAT32" : "ext4",
                 tr("引导分区", "Boot partition"));
        label(44, 254, value);
        label(44, 300, tr("安装完整包；目标语言保持包内设置。",
                         "Install the complete package and keep its target-language setting."));
        if (height >= 600)
            label(44, 346, tr("这是全新安装，会删除原有用户。",
                             "Fresh installation erases existing users."), muted);
    }
    button(24, (int)height - 60, 174, (int)height - 20, tr("返回", "Back"));
    button((int)width - 262, (int)height - 60, (int)width - 24, (int)height - 20,
           tr("清空并安装 (F8)", "Erase and install (F8)"), model.can_confirm());
    footer();
}

const char *progress_stage_text(unsigned stage)
{
    switch (stage)
    {
        case XJ_INST_NATIVE_STAGE_PREFLIGHT: return tr("检查目标与安装包", "Checking target and packages");
        case XJ_INST_NATIVE_STAGE_PARTITIONING: return tr("建立和校验分区表", "Building and verifying the partition table");
        case XJ_INST_NATIVE_STAGE_FORMATTING: return tr("格式化主分区", "Formatting the system partition");
        case XJ_INST_NATIVE_STAGE_DIRECTORIES: return tr("创建系统目录", "Creating system directories");
        case XJ_INST_NATIVE_STAGE_COPYING: return tr("写入系统文件", "Writing system files");
        case XJ_INST_NATIVE_STAGE_LINKS: return tr("建立文件链接", "Creating file links");
        case XJ_INST_NATIVE_STAGE_METADATA: return tr("写入文件属性", "Writing file attributes");
        case XJ_INST_NATIVE_STAGE_BUILDING_ESP: return tr("建立引导分区", "Building the boot partition");
        case XJ_INST_NATIVE_STAGE_VERIFYING_ROOT: return tr("完整读回校验系统分区", "Verifying the complete system partition");
        case XJ_INST_NATIVE_STAGE_VERIFYING_ESP: return tr("校验引导分区", "Verifying the boot partition");
        case XJ_INST_NATIVE_STAGE_ACTIVATING: return tr("同步并发布启动配置", "Syncing and publishing boot configuration");
        case XJ_INST_NATIVE_STAGE_COMPLETE: return tr("安装完成", "Installation complete");
        default: return tr("等待安装任务", "Waiting for the installation job");
    }
}

void draw_progress()
{
    header(tr("关闭此界面不会取消已提交的内核任务。", "Closing this UI does not cancel a submitted kernel job."));
    rect(24, 112, (int)width - 24, (int)height - 142, panel);
    const char *title = tr("请求已提交，等待任务状态。", "Request submitted; waiting for job status.");
    UINT32 color = blue;
    if (model.query_failed)
    {
        title = tr("无法查询状态；任务可能仍在运行。请勿断电。",
            "Status is unavailable; the job may still be running. Keep power on.");
        color = red;
    }
    else if (model.uncertain())
    {
        title = tr("写入结果未知，任务已隔离；不要自动重试。",
            "The write outcome is unknown or quarantined. Do not retry automatically.");
        color = red;
    }
    else if (model.succeeded())
    {
        title = tr("安装已完成并持久化验证。", "Installation completed and passed durable verification.");
        color = green;
    }
    else if (model.have_job)
    {
        if (model.job.state == XJ_INST_NATIVE_JOB_QUEUED)
            title = tr("任务已排队；开始前仍会复核目标。", "Job queued; the target will be revalidated before writes.");
        else if (model.job.state == XJ_INST_NATIVE_JOB_RUNNING)
            title = tr("正在建立和校验分区，请保持电源。", "Building and verifying partitions. Keep power on.");
        else if (model.job.state == XJ_INST_NATIVE_JOB_CANCELLED)
            title = tr("排队任务已取消。", "The queued job was cancelled.");
        else if (model.job.state == XJ_INST_NATIVE_JOB_FAILED)
        {
            title = tr("安装未完成。请检查错误后重新选择目标。",
                "Installation did not complete. Review the error before selecting again.");
            color = red;
        }
    }
    label(44, 152, title, color);
    unsigned progress = model.have_job ? model.job.progress_permille : 0;
    if (!model.succeeded() && progress >= 1000) progress = 999;
    if (model.succeeded()) progress = 1000;
    const int bar_left = 44, bar_right = (int)width - 44;
    rect(bar_left, 200, bar_right, 226, 0xD7EAFFFF);
    int fill = (bar_right - bar_left - 2) * (int)progress / 1000;
    if (fill) rect(bar_left + 1, 201, bar_left + fill, 225, color);
    char percentage[32];
    snprintf(percentage, sizeof(percentage), "%u.%u%%", progress / 10, progress % 10);
    label((int)width - 150, 174, percentage, color);
    label(44, 246, progress_stage_text(model.succeeded() ? XJ_INST_NATIVE_STAGE_COMPLETE :
        model.job.progress_stage), color);
    if (model.have_job && model.job.error)
    {
        char value[96];
        snprintf(value, sizeof(value), "%s %lld", tr("任务错误:", "Job error:"), (long long)model.job.error);
        label(44, 282, value, red);
    }
    else if (model.have_job && model.job.total_units && !model.succeeded())
    {
        char value[160];
        if (model.job.progress_stage == XJ_INST_NATIVE_STAGE_COPYING)
        {
            char completed[48], total[48];
            bytes_text(model.job.completed_units, completed, sizeof(completed));
            bytes_text(model.job.total_units, total, sizeof(total));
            snprintf(value, sizeof(value), "%s / %s", completed, total);
        }
        else snprintf(value, sizeof(value), "%s: %llu / %llu", tr("本步骤完成量", "Step work completed"),
            (unsigned long long)model.job.completed_units, (unsigned long long)model.job.total_units);
        label(44, 282, value, muted);
    }
    if (model.succeeded())
    {
        label(44, 282, tr("请关机，移除安装介质，再从目标硬盘启动。",
            "Shut down, remove the installation media, then boot from the target disk."));
        char size[48], value[160];
        bytes_text(model.job.package_data_bytes, size, sizeof(size));
        snprintf(value, sizeof(value), "%s %llu / %s", tr("完整包记录与数据:", "Complete package records/data:"),
            (unsigned long long)model.job.package_records, size);
        if (height >= 600) label(44, 324, value, muted);
        button((int)width - 210, (int)height - 60, (int)width - 24, (int)height - 20,
            tr("关闭计算机", "Shut down"));
    }
    else if (model.terminal() && !model.uncertain() && !model.query_failed)
        button(24, (int)height - 60, 174, (int)height - 20, tr("返回目标", "Back to targets"));
    else if (model.have_job && model.job.state == XJ_INST_NATIVE_JOB_QUEUED && !model.query_failed)
        button(24, (int)height - 60, 194, (int)height - 20, tr("取消排队任务", "Cancel queued job"));
    if (model.query_failed)
        button(24, (int)height - 60, 194, (int)height - 20, tr("重新查询", "Retry status"));
    if (height >= 600)
        label(44, 376, tr("只有完整校验和最终同步成功后才报告完成。",
        "Completion requires full verification and final sync."), muted);
    if (model.cleanup_error)
        label(44, (int)height - 166, tr("闲置目标引用清理失败；已启动任务仍由内核保留。",
        "Unused-target cleanup failed; the submitted job remains kernel-owned."), red);
    footer();
}

void render()
{
    if (small_window())
    {
        header(tr("窗口过小，安装操作已禁用。", "Window too small; install actions are disabled."));
        label(24, 140, tr("请使用至少 640 × 480 的显示区域。", "Use a display area of at least 640 × 480."), white);
    }
    else if (page == Confirm) draw_confirm();
    else if (page == Progress) draw_progress();
    else draw_home();
    xapi_RefreshWindow(window_handle);
    // Queued clicks from an older rendered page cannot confirm a new page.
    __atomic_add_fetch(&display_frame, 1, __ATOMIC_RELEASE);
    dirty = false;
}

void close_ui()
{
    xj_inst_native_i64 result = model.close();
    if (result < 0)
    {
        set_notice(tr("无法释放闲置引用；界面仍保留任务状态。", "Unable to release idle references; job tracking is retained."));
        return;
    }
    leave_requested = true;
}

// Mouse and keyboard activations share the same owner-thread submission path.
// Enter only opens review; a different key (F8) is required to erase the disk.
void submit_installation()
{
    if (!model.can_confirm() || !authorize()) return;
    if (!model.submit())
    {
        notice[0] = 0;
        page = Progress;
        poll_ticks = 0;
    }
    else
    {
        page = Home;
        set_notice(tr("请求被拒绝；请刷新目标后重新确认。", "Request refused; refresh targets and confirm again."));
    }
    dirty = true;
}

void shutdown_after_success()
{
    if (!model.succeeded()) return;
    INT64 result = (INT64)xapi_PowerAction(XPOWER_SHUTDOWN);
    if (result < 0)
        set_notice(tr("关机请求被拒绝，安装结果仍保留。",
                      "Shutdown was refused; the verified result is retained."));
}

void key_down(UINT64 key)
{
    if (key == XKEY_F2)
    {
        language = language == XJ380_LANGUAGE_EN_US ? XJ380_LANGUAGE_ZH_CN : XJ380_LANGUAGE_EN_US;
        dirty = true;
        return;
    }
    if (small_window()) return;
    if (page == Home)
    {
        if (key == XKEY_F5) refresh_targets();
        else if (key == XKEY_F3)
        {
            model.choose_filesystem(model.filesystem == XJ_INST_NATIVE_FILESYSTEM_EXT4 ?
                XJ_INST_NATIVE_FILESYSTEM_FAT32 : XJ_INST_NATIVE_FILESYSTEM_EXT4);
            dirty = true;
        }
        // PS/2 and USB currently publish Enter as LF; retain the public enum
        // value for callers that supply canonical special-key events.
        else if ((key == '\n' || key == XKEY_ENTER) && model.can_confirm()) { page = Confirm; dirty = true; }
        else if ((key == XKEY_UP || key == XKEY_DOWN) && model.targets.count)
        {
            int selected = model.selected + (key == XKEY_UP ? -1 : 1);
            if (selected >= 0 && model.choose((unsigned)selected))
            {
                first_row = (unsigned)selected / visible_rows() * visible_rows();
                dirty = true;
            }
        }
    }
    else if (page == Confirm)
    {
        if (key == XKEY_ESC) { page = Home; dirty = true; }
        else if (key == XKEY_F8) submit_installation();
    }
    else if (key == XKEY_F12) shutdown_after_success();
}

void click(UINT64 x, UINT64 y)
{
    if (inside(x, y, (int)width - 292, 20, (int)width - 202, 60)) language = XJ380_LANGUAGE_ZH_CN;
    else if (inside(x, y, (int)width - 192, 20, (int)width - 102, 60)) language = XJ380_LANGUAGE_EN_US;
    else if (inside(x, y, (int)width - 92, 20, (int)width - 16, 60)) { close_ui(); return; }
    else if (small_window()) return;
    else if (page == Home)
    {
        int filesystem_x = left_width() + 24;
        if (inside(x, y, filesystem_x, 198, filesystem_x + 108, 236))
        {
            model.choose_filesystem(XJ_INST_NATIVE_FILESYSTEM_EXT4);
            dirty = true;
            return;
        }
        if (inside(x, y, filesystem_x + 120, 198, filesystem_x + 232, 236))
        {
            model.choose_filesystem(XJ_INST_NATIVE_FILESYSTEM_FAT32);
            dirty = true;
            return;
        }
        unsigned rows = visible_rows();
        int left = left_width();
        for (unsigned row = 0; row < rows && first_row + row < model.targets.count; ++row)
            if (inside(x, y, 40, 164 + (int)row * 52, left, 208 + (int)row * 52))
            {
                model.choose(first_row + row);
                dirty = true;
                return;
            }
        int controls = (int)height - 194;
        if (inside(x, y, 40, controls, 124, controls + 36) && first_row)
            first_row = first_row > rows ? first_row - rows : 0;
        else if (inside(x, y, 136, controls, 220, controls + 36) && first_row + rows < model.targets.count)
            first_row += rows;
        else if (inside(x, y, 24, (int)height - 60, 174, (int)height - 20)) refresh_targets();
        else if (inside(x, y, (int)width - 210, (int)height - 60, (int)width - 24, (int)height - 20) &&
                 model.can_confirm()) page = Confirm;
    }
    else if (page == Confirm)
    {
        if (inside(x, y, 24, (int)height - 60, 174, (int)height - 20)) page = Home;
        else if (inside(x, y, (int)width - 262, (int)height - 60, (int)width - 24, (int)height - 20) &&
                 model.can_confirm()) submit_installation();
    }
    else
    {
        if (model.succeeded() &&
            inside(x, y, (int)width - 210, (int)height - 60, (int)width - 24, (int)height - 20))
            shutdown_after_success();
        else if (inside(x, y, 24, (int)height - 60, 194, (int)height - 20))
        {
            if (model.query_failed) { if (authorize()) model.poll(); }
            else if (model.terminal() && !model.uncertain())
            {
                if (!model.release_terminal()) { page = Home; refresh_targets(); }
            }
            else if (model.have_job && model.job.state == XJ_INST_NATIVE_JOB_QUEUED) model.cancel_queued();
        }
    }
    dirty = true;
}

void message_handler(UINT64 type, UINT64 h_data, UINT64 l_data)
{
    if (type != MSG_LBUTTON && type != MSG_RESIZE && type != MSG_KEYDOWN) return;
    inputs.push({type, h_data, l_data, __atomic_load_n(&display_frame, __ATOMIC_ACQUIRE)});
}

int run(int argc, char *argv[], char *envp[])
{
    (void)argc; (void)argv; (void)envp;
    model.initialize();
    XWINDOW window = {};
    window.title = tr("XJ380 安装程序", "XJ380 Installer");
    window.sets = XWIN_FULL_SCR;
    xapi_CreateWindow(&window_handle, &window);
    if (!window_handle) return 1;
    xapi_GetWindowSize(window_handle, &width, &height);
    SetMsgPrcor(window_handle, message_handler);
    refresh_targets();
    while (!leave_requested)
    {
        if (inputs.take_overflow()) set_notice(tr("输入过多，请重新操作。", "Input queue full; repeat the action."));
        if (dirty) render();
        installer_ui::InputEvent event;
        while (inputs.pop(&event))
        {
            if (event.type == MSG_RESIZE)
            {
                width = event.first;
                height = event.second;
                dirty = true;
                break;
            }
            if (event.frame != __atomic_load_n(&display_frame, __ATOMIC_ACQUIRE)) continue;
            if (event.type == MSG_KEYDOWN) key_down(event.second);
            else click(event.first, event.second);
            break;
        }
        if (model.has_job() && !model.query_failed && ++poll_ticks >= 5)
        {
            model.poll();
            poll_ticks = 0;
            dirty = true;
        }
        if (dirty && !leave_requested) render();
        xapi_Sleep(100);
    }
    xapi_CloseWindow(window_handle);
    return 0;
}
} // namespace

extern "C" int installer_main_cpp(int argc, char *argv[], char *envp[]) asm("_Z4mainiPPcS0_");
extern "C" int installer_main_cpp(int argc, char *argv[], char *envp[])
{
    return run(argc, argv, envp);
}

extern "C" int main(int argc, char *argv[], char *envp[])
{
    return run(argc, argv, envp);
}
