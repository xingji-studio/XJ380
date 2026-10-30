#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <cerrno>
#include <mutex>
#include <thread>
#include <atomic>
#include <initializer_list>
#include "../include/user/permission_types.h"

struct UserInfo
{
    char name[64];
    UserType user_type;
    UserPermisson user_prms;
    char **envp;
    size_t envc;
    int fgproc;
    char password[64];
};
enum { TASK_APPLICATION_LEVEL = 2, RUNNING = 1, DEATH = 3, OUT = 6, ZOMBIE = 7 };
struct process_control_block
{
    size_t pid = 42;
    uint64_t ppid = 1;
    char name[32] = "permissions-test";
    char *exe_path = (char *)"/apps/probe/probe.elf";
    UserInfo permission_user = {};
    uint64_t permission_revision = 1;
    char permission_directory[4096] = "/apps/probe";
    bool permission_file_dialog = false;
    int status = RUNNING;
};
using pcb_t = process_control_block *;
struct Node;
struct thread_control_block
{
    pcb_t parent_group;
    size_t tid = 1;
    int task_level = TASK_APPLICATION_LEVEL, status = RUNNING;
    unsigned ime_config_depth = 0;
    unsigned ime_storage_depth = 0;
    int file_access_error = 0;
    const char *permission_profile_owner = nullptr;
    Node *cwd = nullptr;
    unsigned permission_dialog_launch_depth = 0;
    Node *permission_dialog_reader = nullptr;
    bool permission_terminal_launch = false;
};
using tcb_t = thread_control_block *;
struct Node { Node *parent; int type; const char *path; Node *linkto = nullptr; };
using vfs_node_t = Node *;
enum { file_dir = 2, file_block = 4, file_symlink = 16, file_pipe = 256, file_socket = 512,
       file_stream = 8, file_ptmx = 2048, file_pts = 4096 };
enum { IME_FILE_READ, IME_FILE_WRITE, IME_FILE_REMOVE, IME_FILE_MOUNT, IME_FILE_LOOKUP,
       IME_FILE_LIST, IME_FILE_STAT, IME_FILE_READ_WRITE };
static Node *rootdir;
static Node *alias_parent;
static thread_local tcb_t active_task;
static thread_local int locked;
static tcb_t get_current_task() { return active_task; }
struct spin_t { std::mutex mutex; };
#define SPIN_INIT {}
spin_t create_thread_lock;
static void spin_lock(spin_t *s) { assert(!locked); s->mutex.lock(); ++locked; }
static void spin_unlock(spin_t *s) { assert(locked == 1); --locked; s->mutex.unlock(); }
static void scheduler_sleep_ns(uint64_t) { assert(!locked); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
#include "permissions_normalize.inc"
static Node *vfs_open(const char *path)
{
    assert(!locked);
    return alias_parent && strcmp(path, "/alias") == 0 ? alias_parent : nullptr;
}
static int closed_nodes;
static int vfs_close(Node *) { assert(!locked); ++closed_nodes; return 0; }
static char *vfs_cwd_path_build(char *path)
{
    if (path[0] == '/') return normalize_path(path);
    const char *base = active_task && active_task->cwd ? active_task->cwd->path : "/";
    size_t n = strlen(base) + strlen(path) + 2;
    char *joined = (char *)malloc(n);
    snprintf(joined, n, "%s/%s", base, path);
    char *result = normalize_path(joined);
    free(joined);
    return result;
}
static char *vfs_get_fullpath(Node *n) { assert(!locked); return strdup(n->path); }
static UserInfo root_user = {}, login_user = {};
static UserInfo *current_user = &login_user;
static pcb_t kernel_group;
static bool session_ready = true;
static bool user_session_is_ready() { return session_ready; }
struct page_directory_t {};
#include "permissions_api.inc"
#include "permissions_launch.inc"
static void *checked_calloc(size_t n, size_t size) { assert(!locked); return calloc(n, size); }
static void checked_free(void *p) { assert(!locked); free(p); }
#define calloc checked_calloc
#define free checked_free
#include "permissions_production.inc"
#undef calloc
#undef free

static void custom(UserInfo &u, uint8_t bits)
{
    u = {};
    strcpy(u.name, "tester");
    u.user_type = XUT_Custom;
    u.user_prms = user_permissions_from_mask(bits);
}

static void test_launch_credentials_and_picker()
{
    process_control_block parent, child;
    thread_control_block task{&parent};
    active_task = &task;
    custom(parent.permission_user, XPERM_SR | XPERM_SW);
    strcpy(parent.permission_user.name, "old-owner");
    strcpy(parent.permission_user.password, "never-copy");
    parent.permission_file_dialog = true;
    custom(login_user, XPERM_CS);
    strcpy(login_user.name, "new-owner");
    strcpy(login_user.password, "session-secret");
    permissions_process_init(&child, &parent, XPCS_SESSION);
    assert(child.permission_user.user_type == XUT_Custom && mask_of(&child.permission_user) == XPERM_CS);
    assert(!strcmp(child.permission_user.name, "new-owner") && !child.permission_user.password[0]);
    assert(!child.permission_directory[0] && !child.permission_file_dialog);
    assert(permissions_launch_matches(&child, &parent, XPCS_SESSION));

    permissions_process_init(&child, &parent, XPCS_VISITOR);
    assert(child.permission_user.user_type == XUT_Visitor && mask_of(&child.permission_user) == 96);
    assert(!strcmp(child.permission_user.name, "new-owner") && !child.permission_user.password[0]);
    assert(permissions_launch_matches(&child, &parent, XPCS_VISITOR));
    assert(!permissions_launch_matches(&child, &parent, XPCS_INHERIT));
    permissions_process_init(&child, &parent, XPCS_INHERIT);
    assert(mask_of(&child.permission_user) == (XPERM_SR | XPERM_SW));
    assert(!strcmp(child.permission_user.name, "old-owner") && !child.permission_user.password[0]);
    assert(!strcmp(child.permission_directory, parent.permission_directory) && !child.permission_file_dialog);
    assert(permissions_launch_matches(&child, &parent, XPCS_INHERIT));
    assert(!strcmp(parent.permission_user.password, "never-copy"));

    session_ready = false;
    root_user.user_type = XUT_Root;
    strcpy(root_user.name, "Root");
    permissions_process_init(&child, &parent, XPCS_SESSION);
    assert(child.permission_user.user_type == XUT_Admin && mask_of(&child.permission_user) == 124);
    assert(!strcmp(child.permission_user.name, "Root"));
    permissions_process_init(&child, nullptr, XPCS_SESSION);
    assert(child.permission_user.user_type == XUT_Admin);
    permissions_process_init(&child, &parent, XPCS_INHERIT);
    assert(mask_of(&child.permission_user) == (XPERM_SR | XPERM_SW));
    session_ready = true;
    // A logged-in Visitor or Custom is never replaced by the Admin fallback.
    login_user.user_type = XUT_Visitor;
    permissions_process_init(&child, nullptr, XPCS_SESSION);
    assert(child.permission_user.user_type == XUT_Visitor);
    custom(login_user, XPERM_R);
    permissions_process_init(&child, nullptr, XPCS_SESSION);
    assert(mask_of(&child.permission_user) == XPERM_R);

    parent.permission_user.user_type = XUT_Visitor;
    Node system_dir{nullptr, file_dir, "/system"};
    Node system_data{&system_dir, 0, "/system/kernel.krl"};
    Node foreign_settings{nullptr, 0, "/users/another/settings.json"};
    Node ordinary{nullptr, 0, "/config/README.md"};
    Node resource{nullptr, 0, "/system/resources/icon/folder.png"};
    Node image{nullptr, 0, XJ380_FILE_DIALOG_PATH};
    for (Node *node : {&system_dir, &system_data, &foreign_settings, &ordinary, &resource})
    {
        assert(permissions_file_access(node, nullptr, IME_FILE_STAT));
        assert(permissions_file_access(node, nullptr, IME_FILE_LIST));
        assert(!permissions_file_access(node, nullptr, IME_FILE_WRITE));
        assert(!permissions_file_access(node, nullptr, IME_FILE_READ_WRITE));
    }
    assert(permissions_file_access(&system_dir, nullptr, IME_FILE_READ));
    for (Node *node : {&system_data, &foreign_settings, &ordinary})
        assert(!permissions_file_access(node, nullptr, IME_FILE_READ));
    assert(permissions_file_access(&resource, nullptr, IME_FILE_READ));
    permissions_process_exec(&parent);
    assert(!parent.permission_file_dialog);
    assert(!permissions_file_access(&system_dir, nullptr, IME_FILE_LIST));
    assert(!permissions_file_access(&image, nullptr, IME_FILE_READ));
    Node terminal{nullptr, 0, XJ380_TERMINAL_PATH};
    assert(!permissions_file_access(&terminal, nullptr, IME_FILE_READ));
    {
        PermissionTerminalLaunchScope scope(true);
        assert(permissions_file_access(&terminal, nullptr, IME_FILE_READ));
        assert(!permissions_file_access(&terminal, nullptr, IME_FILE_WRITE));
        assert(!permissions_file_access(&image, nullptr, IME_FILE_READ));
        assert(!permissions_file_access(&ordinary, nullptr, IME_FILE_READ));
        scope.finish();
        assert(!task.permission_terminal_launch && !permissions_file_access(&terminal, nullptr, IME_FILE_READ));
    }
    assert(!task.permission_terminal_launch);
    {
        PermissionDialogLaunchScope scope;
        assert(task.permission_dialog_launch_depth == 1);
        assert(permissions_file_access(&image, nullptr, IME_FILE_READ));
        assert(!permissions_file_access(&image, nullptr, IME_FILE_WRITE));
        assert(!permissions_file_access(&system_data, nullptr, IME_FILE_READ));
        assert(!permissions_file_access(&ordinary, nullptr, IME_FILE_READ));
    }
    assert(task.permission_dialog_launch_depth == 0);
    assert(!permissions_file_access(&image, nullptr, IME_FILE_READ));
    int before = closed_nodes;
    { PermissionDialogReaderScope reader(&ordinary); }
    assert(closed_nodes == before + 1 && !task.permission_dialog_reader);
    {
        PermissionDialogReaderScope reader(&ordinary);
        permissions_thread_exit(&task);
    }
    assert(closed_nodes == before + 2 && !task.permission_dialog_reader);
}

static PermissionPrompt await_prompt()
{
    PermissionPrompt p = {};
    for (unsigned i = 0; i < 2000; ++i)
    {
        if (permissions_prompt(&p)) return p;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(false && "permission queue timed out");
    return p;
}

static void tests()
{
    assert(user_type_permission_mask(XUT_Root) == 127);
    assert(user_type_permission_mask(XUT_System) == 127);
    assert(user_type_permission_mask(XUT_Admin) == 124);
    assert(user_type_permission_mask(XUT_Visitor) == 96);
    for (unsigned mask = 0; mask < 128; ++mask)
        assert(user_permission_mask(user_permissions_from_mask(mask)) == mask);
    process_control_block app, other;
    thread_control_block task{&app}, task2{&other};
    active_task = &task;
    permissions_set_backend(false);
    // Exhaustively check unavailable grants and the preservation of already-owned bits.
    for (unsigned existing = 0; existing < 128; ++existing)
        for (unsigned wanted = 0; wanted < 128; ++wanted)
        {
            custom(app.permission_user, existing);
            custom(login_user, 0);
            assert(permissions_request(wanted) == (int)(wanted & ~existing));
            assert(permissions_current_mask() == existing);
        }
    assert(permissions_lift((UserType)99) == -EINVAL);
    assert(permissions_request(128) == -EINVAL);
    custom(app.permission_user, XPERM_SR);
    custom(login_user, XPERM_W);
    assert(permissions_request(XPERM_SR | XPERM_R) == XPERM_R);
    assert(permissions_current_mask() == XPERM_SR);

    // Individual consent is ordered; unavailable SR never gets a dialog.
    custom(app.permission_user, 0);
    custom(login_user, XPERM_R | XPERM_W);
    permissions_set_backend(true);
    int result = -999;
    std::thread waiter([&] { active_task = &task; result = permissions_request(XPERM_R | XPERM_W | XPERM_SR); });
    auto first = await_prompt();
    assert(first.asking == XPERM_R);
    assert(permissions_modal_active());
    permissions_answer(first.token + 9999, true); // A forged/stale token grants nothing.
    assert(permissions_current_mask() == 0);
    permissions_answer(first.token, true);
    auto second = await_prompt();
    assert(second.asking == XPERM_W && second.token != first.token);
    permissions_answer(first.token, true);
    permissions_answer(second.token, false);
    waiter.join();
    assert(result == (XPERM_W | XPERM_SR));
    assert(permissions_current_mask() == XPERM_R);

    // Global FIFO: the second process cannot overtake any item of the first call.
    custom(app.permission_user, 0); custom(other.permission_user, 0); custom(login_user, 127);
    std::thread a([&] { active_task = &task; result = permissions_request(XPERM_R | XPERM_W); });
    first = await_prompt();
    std::thread b([&] { active_task = &task2; assert(permissions_request(XPERM_CS) == 0); });
    permissions_answer(first.token, true);
    second = await_prompt(); assert(second.pid == app.pid && second.asking == XPERM_W);
    permissions_answer(second.token, true);
    auto third = await_prompt(); assert(third.asking == XPERM_CS);
    permissions_answer(third.token, true);
    a.join(); b.join(); assert(result == 0);

    // A changed login invalidates outstanding consent but does not revoke existing SR.
    custom(app.permission_user, XPERM_SR);
    std::thread c([&] { active_task = &task; result = permissions_request(XPERM_SR | XPERM_SW); });
    first = await_prompt();
    UserInfo next_login; custom(next_login, 0);
    permissions_session_publish(&next_login);
    permissions_answer(first.token, true);
    c.join(); assert(result == XPERM_SW && permissions_current_mask() == XPERM_SR);

    // Fork credentials are copied, and subsequent account changes cannot mutate them.
    custom(login_user, XPERM_W); permissions_process_init(&other, nullptr);
    custom(next_login, XPERM_R); permissions_session_publish(&next_login);
    assert(mask_of(&other.permission_user) == XPERM_W);
    permissions_process_init(&app, &other);
    assert(mask_of(&app.permission_user) == XPERM_W);

    // Downgrades are explicit, and Custom comparisons use sets.
    app.permission_user.user_type = XUT_Root;
    assert(permissions_lift(XUT_Admin) == 0 && permissions_current_mask() == 124);
    assert(permissions_lift(XUT_Custom) == 0 && permissions_current_mask() == 124);
    assert(permissions_current_type() == XUT_Custom);
    assert(permissions_lift(XUT_Visitor) == 0 && permissions_current_mask() == 96);

    // Named elevations ask once, including System -> Root which has equal permission bits.
    custom(login_user, 127);
    app.permission_user.user_type = XUT_System;
    std::thread d([&] { active_task = &task; result = permissions_lift(XUT_Root); });
    first = await_prompt(); assert(!first.individual);
    permissions_answer(first.token, true);
    d.join(); assert(result == 0 && permissions_current_type() == XUT_Root);

    custom(app.permission_user, 0);
    std::thread e([&] { active_task = &task; result = permissions_lift(XUT_Admin); });
    first = await_prompt(); assert(first.asking == 124);
    permissions_process_exec(&app);
    permissions_answer(first.token, true);
    e.join(); assert(result == 124 && permissions_current_mask() == 0);

    // Category permissions are independent; cwd never widens the application tree.
    Node root{nullptr, file_dir, "/"}, ordinary{&root, 0, "/apps/probe/data"};
    rootdir = &root;
    strcpy(app.permission_directory, "/apps/probe");
    Node system{&root, file_dir, "/system"};
    Node system_data{&system, 0, "/system/config/private.dat"};
    Node own_settings{&root, 0, "/users/tester/settings.json"};
    Node other_settings{&root, 0, "/users/someone/settings.json"};
    Node home_data{&root, 0, "/users/tester/alarmclock.dat"};
    auto allowed = [&](Node *node, const char *path, int operation, uint8_t bits)
    {
        custom(app.permission_user, bits);
        permissions_clear_file_error();
        return permissions_file_access(node, path, operation);
    };
    assert(allowed(&ordinary, nullptr, IME_FILE_READ, XPERM_R));
    assert(!allowed(&ordinary, nullptr, IME_FILE_WRITE, XPERM_R));
    assert(allowed(&ordinary, nullptr, IME_FILE_WRITE, XPERM_W));
    assert(!allowed(&ordinary, nullptr, IME_FILE_READ, XPERM_W));
    assert(!allowed(&ordinary, nullptr, IME_FILE_READ_WRITE, XPERM_W));
    assert(!allowed(&ordinary, nullptr, IME_FILE_READ, XPERM_NV));
    assert(allowed(&own_settings, nullptr, IME_FILE_READ_WRITE, XPERM_CS));
    assert(!allowed(&own_settings, nullptr, IME_FILE_READ, XPERM_R | XPERM_W | XPERM_NV));
    assert(!allowed(&other_settings, nullptr, IME_FILE_READ, XPERM_ALL));
    assert(!allowed(&home_data, nullptr, IME_FILE_READ, XPERM_R));
    assert(allowed(&home_data, nullptr, IME_FILE_READ_WRITE, XPERM_NV));
    assert(allowed(&system, nullptr, IME_FILE_LIST, XPERM_SV));
    assert(!allowed(&system_data, nullptr, IME_FILE_READ, XPERM_SV));
    assert(allowed(&system_data, nullptr, IME_FILE_READ, XPERM_SR));
    assert(allowed(&system_data, nullptr, IME_FILE_WRITE, XPERM_SW));
    assert(!allowed(&system_data, nullptr, IME_FILE_READ_WRITE, XPERM_SW));
    assert(!allowed(nullptr, "/EFI/BOOT/BOOTX64.EFI", IME_FILE_WRITE, XPERM_NV));
    assert(allowed(nullptr, "/efi/boot/BOOTX64.EFI", IME_FILE_WRITE, XPERM_SW));
    assert(allowed(nullptr, "/system/resources/font/XJ380F.ttf", IME_FILE_READ_WRITE, XPERM_NV));
    assert(!allowed(nullptr, "/system/resources/font/XJ380F.ttf", IME_FILE_READ, XPERM_SR));
    assert(allowed(nullptr, "/system/resources-extra/a", IME_FILE_READ, XPERM_NV));
    assert(allowed(nullptr, "/config/README.md", IME_FILE_READ, XPERM_NV));
    assert(allowed(nullptr, "/systematic/data", IME_FILE_READ, XPERM_NV));
    assert(!allowed(nullptr, "/SYSTEM/MOD/a.sys", IME_FILE_WRITE, XPERM_NV));
    Node home{&root, file_dir, "/users/tester"}; task.cwd = &home;
    assert(!allowed(nullptr, "ordinary.txt", IME_FILE_WRITE, XPERM_W));
    task.cwd = &root;
    assert(allowed(nullptr, "/apps/probe/nested/../saved.txt", IME_FILE_WRITE, XPERM_W));
    assert(!allowed(nullptr, "/apps/probe/../../EFI/boot/a", IME_FILE_WRITE, XPERM_W));
    alias_parent = &system;
    assert(!allowed(nullptr, "/alias/new", IME_FILE_WRITE, XPERM_NV));
    assert(allowed(nullptr, "/alias/new", IME_FILE_WRITE, XPERM_SW));
    custom(app.permission_user, XPERM_SW | XPERM_NV | XPERM_SV);
    assert(permissions_file_move(&system_data, "/system/config/renamed.dat"));
    assert(!permissions_file_move(&system_data, "/tmp/exported.dat"));
    assert(!permissions_file_move(&system, "/tmp/exported-system"));
    custom(app.permission_user, XPERM_SW | XPERM_NV | XPERM_SR);
    assert(permissions_file_move(&system_data, "/tmp/exported.dat"));
    assert(!permissions_file_link(&system_data, "/tmp/linked.dat"));
    assert(permissions_file_link(&system_data, "/system/config/linked.dat"));
    assert(!permissions_file_link(&own_settings, "/tmp/linked-settings.json"));
    custom(app.permission_user, XPERM_W | XPERM_NV);
    assert(permissions_file_move(&ordinary, "/apps/probe/renamed.dat"));
    assert(!permissions_file_move(&ordinary, "/tmp/exported.dat"));
    Node account{&root, file_dir, "/users/someone"};
    custom(app.permission_user, XPERM_ALL);
    assert(!permissions_file_move(&account, "/tmp/renamed-account"));
    Node hardlink{&root, 0, "/tmp/linked.dat", &system_data};
    assert(!allowed(&hardlink, nullptr, IME_FILE_WRITE, XPERM_NV | XPERM_SR));
    assert(allowed(&hardlink, nullptr, IME_FILE_READ, XPERM_NV | XPERM_SR));
    assert(allowed(&hardlink, nullptr, IME_FILE_REMOVE, XPERM_NV));
    Node disk{&root, file_block, "/dev/disk"};
    assert(!allowed(&disk, nullptr, IME_FILE_WRITE, XPERM_W));
    task.ime_storage_depth = 1;
    assert(allowed(&disk, nullptr, IME_FILE_READ_WRITE, 0));
    task.ime_storage_depth = 0;
    Node anonymous{nullptr, file_pipe, "pipe0"};
    Node named_pipe{&root, file_pipe, "/pipe/named"};
    assert(allowed(&anonymous, nullptr, IME_FILE_READ_WRITE, 0));
    assert(!allowed(&named_pipe, nullptr, IME_FILE_READ_WRITE, 0));
    {
        PermissionProfileScope scope("someone");
        assert(allowed(&other_settings, nullptr, IME_FILE_READ_WRITE, 0));
        assert(!allowed(&own_settings, nullptr, IME_FILE_READ_WRITE, XPERM_ALL));
        assert(!allowed(&system_data, nullptr, IME_FILE_READ_WRITE, XPERM_ALL));
        assert(allowed(nullptr, "/system/config/language.dat", IME_FILE_READ, 0));
        assert(!allowed(nullptr, "/system/config/language.dat", IME_FILE_WRITE, XPERM_ALL));
    }
    assert(task.permission_profile_owner == nullptr);
    char dir[128];
    assert(permissions_executable_directory(&ordinary, dir, sizeof(dir)) == 0);
    assert(strcmp(dir, "/apps/probe") == 0);
    permissions_process_exec(&app, "/apps/new");
    assert(!allowed(&ordinary, nullptr, IME_FILE_READ, XPERM_R));
    strcpy(app.permission_directory, "/apps/probe");
    permissions_set_folder_policy([](pcb_t, const char *, int) { return XFD_CONFIRM; });
    assert(!allowed(&home_data, nullptr, IME_FILE_READ, XPERM_NV));
    assert(permissions_file_error() == EAGAIN);
    assert(allowed(&ordinary, nullptr, IME_FILE_READ, XPERM_R));
    assert(!allowed(&system_data, nullptr, IME_FILE_READ, XPERM_NV));
    permissions_set_folder_policy(nullptr);
    permissions_set_backend(false);
    assert(requests == nullptr && tail == nullptr && !permissions_modal_active());
}

int main()
{
    test_launch_credentials_and_picker();
    tests();
    puts("permission origins, picker isolation, policy, FIFO, consent and lifecycle tests passed");
}
