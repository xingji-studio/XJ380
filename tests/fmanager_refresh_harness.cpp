#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>
#include "../include/user/file_access.h"

using UINT64 = uint64_t;
using INT64 = int64_t;
using INT32 = int32_t;
#include "../user/xapi/include/xtext.h"
struct XTextRect { INT32 x, y, width, height; };
using UINT32 = uint32_t;
using HDLE = uint64_t;
struct XCOLOR { uint8_t r, g, b; };
struct XCOLORA { uint8_t r, g, b, a; };
struct DirNode { char filename[256]; uint64_t length; uint8_t filetype; };
enum { MSG_MOVE, MSG_RESIZE, MSG_ROLLER, MSG_LBUTTON, MSG_PASTE, MSG_EDIT, MSG_RBUTTON, MSG_CRL,
       MSG_SPCHAR, MSG_KEYDOWN, MSG_LBUTTON_PRESS, MSG_LBUTTONUP, XKEY_ENTER = 13, XKEY_F5 = 0x105 };
constexpr int SYS_CLOCK_GETTIME = 1;
constexpr int XJ380_LANGUAGE_ZH_CN = 0;
constexpr int XJ380_MOUSE_DOUBLE_CLICK_DEFAULT_MS = 500, XJ380_MOUSE_DOUBLE_CLICK_MIN_MS = 100,
              XJ380_MOUSE_DOUBLE_CLICK_MAX_MS = 1000;
constexpr int XCLIP_EDIT_COPY = 1, XCLIP_EDIT_CUT = 2;
constexpr unsigned XAPI_TEXT_INPUT_BOX_BUFFER_SIZE = 256;
struct XClipInfo { HDLE window; };
#include "../user/fmanager/fm_proto.h"
static void xapi_Sleep(unsigned);
#include "../user/fmanager/fm_events.h"

char current_path[1024] = "/", path_his[20][1024];
int path_p, path_r, fmr_width = FMR_X, fmr_height = FMR_Y;
HDLE handle = 1;
static FmEventQueue events{};
static bool permission_denied;
static void xj380_reset_permission_prompts() {}
static unsigned permission_errors;
static int xj380_ensure_file_access(const char *, uint64_t)
{
    if (!permission_denied) return 0;
    errno = EACCES;
    return -1;
}
static int cached_language;
static UINT64 double_click_timeout;
static bool g_inline_rename_active;
static UINT64 g_inline_rename_box;
static char g_inline_rename_old_name[256];
static std::map<std::string, std::vector<DirNode>> directories;
static UINT64 now_ns;
static unsigned window_width = FMR_X, window_height = FMR_Y;
static bool inject_scroll, reject_begin, reject_commit;
static unsigned native_boxes;
static bool native_visible;
static std::string native_text, renamed_from, renamed_to;
static std::string launched_path;
static std::vector<std::string> launched_args;
struct Counters { unsigned search, png, fa, text, rect, line, reads, begin, commit; };
static Counters counts;

static void xapi_Sleep(unsigned) { std::this_thread::yield(); }
static UINT64 enter_syscall(UINT64, UINT64, UINT64 address, UINT64, UINT64, UINT64, UINT64)
{
    UINT64 *time = (UINT64 *)address;
    time[0] = now_ns / 1000000000;
    time[1] = now_ns % 1000000000;
    return 0;
}
static int xj380_read_language() { ++counts.reads; return 0; }
static UINT64 xj380_read_setting_number(const char *, unsigned value) { ++counts.reads; return value; }
static char *xj380_tr_lang(int, const char *, const char *en) { return (char *)en; }
int xapi_GetPasteInfo(UINT64, XClipInfo *) { return -EBADF; }
void xapi_FinishPaste(UINT64, UINT64) {}
void fm_receive_paste(UINT64) {}
void fm_copy_selected(bool) {}
static void refresh_fmanager_language() { fm_invalidate(FM_LAYOUT); }
void fm_show_error(const char *, const char *)
{
    assert(permission_denied && "Unexpected file-operation error");
    ++permission_errors;
}
static INT64 xj380_launch_desktop_entry(char *path, char **args)
{
    launched_path = path;
    launched_args.clear();
    for (unsigned i = 0; args != nullptr && args[i] != nullptr; ++i) launched_args.emplace_back(args[i]);
    return 1;
}
static void xapi_GetWindowSize(HDLE window, UINT64 *w, UINT64 *h)
{
    assert(window == handle);
    *w = window_width; *h = window_height;
}
static INT64 xapi_BeginPaint(HDLE window, UINT32 w, UINT32 h)
{
    ++counts.begin;
    assert(window == handle && w == window_width && h == window_height);
    return reject_begin ? -EAGAIN : 77;
}
static INT64 xapi_EndPaint(HDLE window, HDLE surface)
{
    ++counts.commit;
    assert(window == handle && surface == 77);
    return reject_commit ? -EAGAIN : 0;
}
static void drawing(HDLE surface) { assert(surface == 77); }
static void xapi_DrawRect(HDLE surface, int, int, int, int, UINT32, bool) { drawing(surface); ++counts.rect; }
static void xapi_DrawLine(HDLE surface, int, int, int, int, UINT32) { drawing(surface); ++counts.line; }
static void xapi_DrawText(HDLE surface, int, int, char *, int, UINT32) { drawing(surface); ++counts.text; }
static INT64 xapi_GetTextMetrics(const XTextStyle *style, const char *text, XTextMetrics *metrics)
{
    *metrics = {};
    metrics->ascent = style->size;
    metrics->descent = style->size / 3;
    metrics->reference_top = -(INT32)style->size;
    metrics->line_height = style->size * 2;
    metrics->advance_x = text ? strlen(text) * style->size / 2 : 0;
    metrics->ink_right = metrics->advance_x;
    metrics->ink_bottom = style->size;
    return 0;
}
static INT64 xapi_GetTextPosition(const XTextStyle *style, const char *, UINT32 offset, INT32 *position)
{
    *position = offset * style->size / 2;
    return 0;
}
static INT64 xapi_DrawTextEx(HDLE surface, INT32 x, INT32 y, const char *text, const XTextStyle *style,
                            UINT32 color, const XTextRect *)
{
    xapi_DrawText(surface, x, y, const_cast<char *>(text), style->size, color);
    return 0;
}
static void xapi_DrawTextTop(HDLE surface, INT32 x, INT32 y, char *text, UINT32 size, UINT32 color)
{
    xapi_DrawText(surface, x, y, text, size, color);
}
static void xapi_DrawMonoTextTop(HDLE surface, INT32 x, INT32 y, char *text, UINT32 color)
{
    xapi_DrawText(surface, x, y, text, 10, color);
}
static int xapi_DrawFA(HDLE surface, int, int, int, char *) { drawing(surface); ++counts.fa; return 16; }
static void xapi_DrawPNG(HDLE surface, int, int, int, int, char *) { drawing(surface); ++counts.png; }
static void xapi_WriteBufferA(HDLE surface, int, int, int, int, XCOLORA *) { drawing(surface); }
static void xapi_ReadBufferA(HDLE surface, int, int, int w, int h, XCOLOR *pixels)
{
    drawing(surface);
    memset(pixels, 0, (size_t)w * h * sizeof(XCOLORA));
}
void fmanager_MessagePrcor(UINT64, UINT64, UINT64);
static void xapi_RefreshPartWindow(HDLE surface, int, int, int, int)
{
    drawing(surface);
    if (inject_scroll)
    {
        inject_scroll = false;
        fmanager_MessagePrcor(MSG_ROLLER, (UINT64)-1, 0);
    }
}
static void xapi_SearchFile(char *path, int32_t *count, DirNode **out)
{
    ++counts.search;
    auto &entries = directories[path];
    *count = (int32_t)entries.size();
    *out = entries.empty() ? nullptr : (DirNode *)malloc(entries.size() * sizeof(DirNode));
    if (*out) memcpy(*out, entries.data(), entries.size() * sizeof(DirNode));
}
static void xapi_SearchFile_freem(DirNode *entries, int32_t) { free(entries); }
static UINT64 xapi_PutTextInputBox(HDLE window, int, int, int, char *text)
{
    assert(window == handle && !need_paint && !native_boxes);
    native_visible = false;
    native_text = text;
    ++native_boxes;
    return 99;
}
static void xapi_DeleteTextInputBox(UINT64 box) { assert(box == 99 && native_boxes == 1); --native_boxes; }
static void xapi_RefreshWindow(HDLE window)
{
    assert(window == handle && native_boxes == 1);
    native_visible = true;
}
static void xapi_GetTextInputBox(UINT64 box, char *text)
{
    assert(box == 99 && native_boxes == 1 && native_text.size() < XAPI_TEXT_INPUT_BOX_BUFFER_SIZE);
    strcpy(text, native_text.c_str());
}
static INT64 xapi_RenameFile(char *old_path, char *new_path)
{
    renamed_from = old_path;
    renamed_to = new_path;
    for (auto &file : directories[current_path])
    {
        if (file.filename == renamed_from.substr(renamed_from.find_last_of('/') + 1))
        {
            strcpy(file.filename, new_path + renamed_to.find_last_of('/') + 1);
            return 0;
        }
    }
    return -ENOENT;
}
static bool fm_path_exists(const char *) { return false; }
static INT64 xapi_Mkdir(char *path)
{
    const char *name = strrchr(path, '/');
    assert(name);
    DirNode entry{};
    strcpy(entry.filename, name + 1);
    entry.filetype = 1;
    directories[current_path].push_back(entry);
    return 0;
}

#include "../user/fmanager/fm_pathp.cpp"
#include "../user/fmanager/fm_processp.cpp"
#include "../user/fmanager/fm_paint.cpp"
#include <fmanager_functions.inc>
void process_crl(int id, UINT64)
{
    if (id == FM_CMD_NEW_FOLDER) fm_new_folder();
    else if (id == FM_CMD_RENAME) fm_rename_selected();
}

static void test_paths()
{
    char extension[32];
    assert(!get_file_type("README", extension, sizeof(extension)) && !extension[0]);
    assert(!get_file_type(".profile", extension, sizeof(extension)));
    assert(!get_file_type("file.", extension, sizeof(extension)));
    assert(!get_file_type("dir.ext/README", extension, sizeof(extension)));
    assert(!get_file_type(nullptr, extension, sizeof(extension)));
    assert(!get_file_type("file.txt", nullptr, 32));
    assert(!get_file_type("file.txt", extension, 0));
    assert(get_file_type("dir.ext/.config.JsOn", extension, sizeof(extension)) && !strcmp(extension, "json"));
    std::string long_name = "file." + std::string(40, 'A');
    assert(!get_file_type(long_name.c_str(), extension, sizeof(extension)) && !extension[0]);
    assert(get_file_type(("file." + std::string(31, 'B')).c_str(), extension, sizeof(extension)));
    assert(strlen(extension) == 31 && extension[0] == 'b');
    strcpy(current_path, "/");
    assert(cat_path("home") && !strcmp(current_path, "/home"));
    assert(cat_path("user") && !strcmp(current_path, "/home/user"));
    revert_path(current_path); assert(!strcmp(current_path, "/home"));
    revert_path(current_path); assert(!strcmp(current_path, "/"));
    revert_path(current_path); assert(!strcmp(current_path, "/"));
    strcpy(current_path, "/home/user///");
    revert_path(current_path); assert(!strcmp(current_path, "/home"));
    memset(current_path, 'x', sizeof(current_path) - 1); current_path[1023] = 0;
    const std::string old_path = current_path;
    assert(!cat_path("a") && current_path == old_path);
    strcpy(current_path, "/");
}

static void test_startup_paths()
{
    char directory[] = "/tmp/xj380-fmanager-startup-XXXXXX";
    assert(mkdtemp(directory));
    std::string executable = std::string(directory) + "/fmanager.elf";
    std::string target = std::string(directory) + "/Folder with spaces";
    std::string named_target = target + "/fmanager.elf";
    FILE *file = fopen(executable.c_str(), "wb");
    assert(file && fclose(file) == 0);
    assert(mkdir(target.c_str(), 0700) == 0 && mkdir(named_target.c_str(), 0700) == 0);

    fm_set_initial_path(0, nullptr);
    assert(!strcmp(current_path, "/"));
    char *self_args[] = {const_cast<char *>(executable.c_str()), nullptr};
    fm_set_initial_path(1, self_args);
    assert(!strcmp(current_path, "/"));

    char *desktop_args[] = {const_cast<char *>(target.c_str()), nullptr};
    fm_set_initial_path(1, desktop_args);
    assert(current_path == target);
    char *shell_args[] = {self_args[0], desktop_args[0], nullptr};
    fm_set_initial_path(2, shell_args);
    assert(current_path == target);
    char *named_args[] = {const_cast<char *>(named_target.c_str()), nullptr};
    fm_set_initial_path(1, named_args);
    assert(current_path == named_target);

    fm_set_initial_path(0, nullptr);
    assert(!strcmp(current_path, "/"));
    fm_set_initial_path(1, nullptr);
    assert(!strcmp(current_path, "/"));
    char *empty_args[] = {self_args[0], (char *)"", nullptr};
    fm_set_initial_path(2, empty_args);
    assert(!strcmp(current_path, "/"));
    std::string long_path(sizeof(current_path), 'x');
    char *long_args[] = {self_args[0], const_cast<char *>(long_path.c_str()), nullptr};
    fm_set_initial_path(2, long_args);
    assert(!strcmp(current_path, "/"));

    assert(unlink(executable.c_str()) == 0 && rmdir(named_target.c_str()) == 0);
    assert(rmdir(target.c_str()) == 0 && rmdir(directory) == 0);
}

static void test_queue()
{
    FmEventQueue queue{};
    FmEvent event{};
    assert(queue.push({MSG_MOVE, 1, 2, 0}) && queue.push({MSG_MOVE, 3, 4, 0}));
    assert(queue.pop(&event) && event.high == 3 && event.low == 4 && !queue.pop(&event));
    assert(queue.push({MSG_RESIZE, 800, 450, 0}) && queue.push({MSG_RESIZE, 900, 550, 0}));
    assert(queue.pop(&event) && event.high == 900);
    assert(queue.push({MSG_ROLLER, 1, 0, 0}) && queue.push({MSG_ROLLER, 2, 0, 0}));
    assert(queue.push({MSG_ROLLER, (UINT64)-1, 0, 0}));
    assert(queue.pop(&event) && event.high == 3);
    assert(queue.pop(&event) && (INT64)event.high == -1);
    for (unsigned i = 0; i < FmEventQueue::Capacity; ++i) assert(queue.push({MSG_CRL, i, 0, 0}));
    assert(!queue.push({MSG_LBUTTON, 55, 0, 0}));
    for (unsigned i = 0; i < FmEventQueue::Capacity; ++i) assert(queue.pop(&event) && event.high == i);
    assert(!queue.pop(&event));
    constexpr unsigned total = 100000;
    std::thread producer([&] {
        for (unsigned i = 0; i < total; ++i)
            while (!queue.push({MSG_CRL, i, 0, 0})) std::this_thread::yield();
    });
    for (unsigned i = 0; i < total; ++i)
    {
        while (!queue.pop(&event)) std::this_thread::yield();
        assert(event.high == i);
    }
    producer.join();
}

static DirNode entry(const char *name, bool directory)
{
    DirNode result{};
    strcpy(result.filename, name);
    result.filetype = directory;
    return result;
}
static void click(int x, int y)
{
    now_ns += 100000000;
    fmanager_MessagePrcor(MSG_LBUTTON, x, y);
}

int main()
{
    test_paths();
    test_startup_paths();
    test_queue();
    for (unsigned i = 0; i < 40; ++i)
    {
        char name[32]; snprintf(name, sizeof(name), "folder%03u", i);
        directories["/"].push_back(entry(name, true));
    }
    directories["/apps"] = {entry("zeta.txt", false), entry("README", false)};
    directories["/folder000"] = {entry("child.txt", false)};
    load_preferences();
    paint_dir(current_path);
    assert(file_count == 40 && counts.search == 1 && counts.png == 1 && counts.reads == 2);
    counts = {};
    fmanager_MessagePrcor(MSG_ROLLER, (UINT64)-1, 0);
    fm_process_pending_events(); fm_render_pending();
    assert(file_count_base == 3 && !counts.search && !counts.png && !counts.fa && !counts.reads);
    printf("cached_scroll: search=%u png=%u svg=%u settings=%u commits=%u\n",
           counts.search, counts.png, counts.fa, counts.reads, counts.commit);
    counts = {};
    inject_scroll = true;
    fm_invalidate(FM_LIST); fm_render_pending();
    assert(file_count_base == 3); // Callback only publishes; the current frame's state is stable.
    fm_process_pending_events(); fm_render_pending();
    assert(file_count_base == 6 && counts.commit == 2 && !need_paint);
    reject_commit = true; fm_invalidate(FM_LIST); fm_render_pending();
    assert(need_paint); reject_commit = false; fm_render_pending(); assert(!need_paint);
    reject_begin = true; fm_invalidate(FM_LIST); fm_render_pending();
    assert(need_paint); reject_begin = false; fm_render_pending(); assert(!need_paint);

    // Directory navigation and row selection in the same batch must use the new cache.
    click(20, 148 + 2 * 34); click(180, 150);
    fm_process_pending_events(); fm_render_pending();
    assert(!strcmp(current_path, "/apps") && file_count == 2 && choosing_index == 0 && !need_duopage);
    assert(!strcmp(file_dir_cache[0].filename, "README"));
    click(20, 150); click(180, 150); click(180, 150); click(180, 150);
    fm_process_pending_events(); fm_render_pending();
    assert(!strcmp(current_path, "/folder000") && file_count == 1 && choosing_index == 0);
    click(180, 150); fm_process_pending_events();
    assert(launched_path == "/folder000/child.txt");

    // A pending selection is painted before installation of the native rename box.
    fm_invalidate(FM_SELECTION);
    fmanager_MessagePrcor(MSG_CRL, FM_CMD_RENAME, 0);
    fm_process_pending_events(); fm_render_pending();
    assert(g_inline_rename_active && native_boxes == 1 && !need_paint);
    assert(native_visible && native_text == "child.txt" && !strcmp(g_inline_rename_old_name, "child.txt"));
    fmanager_MessagePrcor(MSG_KEYDOWN, 0, XKEY_F5);
    fm_process_pending_events(); fm_render_pending();
    assert(!g_inline_rename_active && !native_boxes && !need_paint);
    fmanager_MessagePrcor(MSG_CRL, FM_CMD_NEW_FOLDER, 0);
    fm_process_pending_events(); fm_render_pending();
    assert(g_inline_rename_active && native_boxes == 1 && !need_paint);
    assert(!strcmp(file_dir_cache[choosing_index + file_count_base].filename, "folder0"));
    assert(native_visible && native_text == "folder0" && !strcmp(g_inline_rename_old_name, "folder0"));
    native_text = "menu-regression";
    fmanager_MessagePrcor(MSG_KEYDOWN, 0, '\n');
    fm_process_pending_events(); fm_render_pending();
    assert(!g_inline_rename_active && !native_boxes && !need_paint);
    assert(renamed_from == "/folder000/folder0" && renamed_to == "/folder000/menu-regression");
    assert(fm_select_file_by_name("menu-regression"));
    fm_invalidate(FM_SELECTION);
    fmanager_MessagePrcor(MSG_CRL, FM_CMD_RENAME, 0);
    fm_process_pending_events(); fm_render_pending();
    assert(native_text == "menu-regression" && g_inline_rename_active);
    fm_invalidate(FM_LAYOUT); fm_render_pending();
    assert(!g_inline_rename_active && !native_boxes && !need_paint);
    // Archive associations pass the full document path as a distinct argument,
    // including spaces and uppercase suffixes.
    strcpy(current_path, "/archive-tests");
    directories[current_path] = {entry("bundle.TAR", false), entry("my files.ZIP", false)};
    fm_invalidate(FM_RELOAD | FM_LAYOUT);
    fm_render_pending();
    for (const char *name : {"bundle.TAR", "my files.ZIP"})
    {
        assert(fm_select_file_by_name(name));
        fm_reset_click();
        int y = 148 + choosing_index * 24 + 8;
        click(180, y);
        click(180, y);
        fm_process_pending_events();
        fm_render_pending();
        assert(launched_path == "/apps/system/xarchive/xarchive.elf");
        assert(launched_args.size() == 2 && launched_args[0] == launched_path);
        assert(launched_args[1] == std::string("/archive-tests/") + name);
    }

    unsigned previous_count = file_count;
    permission_denied = true;
    strcpy(current_path, "/system");
    fm_invalidate(FM_RELOAD | FM_LAYOUT);
    fm_render_pending();
    assert(!strcmp(current_path, "/archive-tests") && (unsigned)file_count == previous_count && permission_errors == 1);
    fm_render_pending();
    assert(permission_errors == 1); // A rejected reload must not prompt every frame.
    permission_denied = false;
    puts("event_fifo=100000 paths=passed startup_paths=passed deferred_input=passed navigation=passed rename=passed");
}
