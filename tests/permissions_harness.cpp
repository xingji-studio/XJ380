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
    char *exe_path = (char *)"/apps/probe.elf";
    UserInfo permission_user = {};
    uint64_t permission_revision = 1;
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
    Node *cwd = nullptr;
};
using tcb_t = thread_control_block *;
struct Node { Node *parent; int type; const char *path; };
using vfs_node_t = Node *;
enum { file_dir = 1, IME_FILE_READ, IME_FILE_WRITE, IME_FILE_REMOVE, IME_FILE_MOUNT };
static thread_local tcb_t active_task;
static thread_local int locked;
static tcb_t get_current_task() { return active_task; }
struct spin_t { std::mutex mutex; };
#define SPIN_INIT {}
spin_t create_thread_lock;
static void spin_lock(spin_t *s) { assert(!locked); s->mutex.lock(); ++locked; }
static void spin_unlock(spin_t *s) { assert(locked == 1); --locked; s->mutex.unlock(); }
static void scheduler_sleep_ns(uint64_t) { assert(!locked); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
static char *normalize_path(const char *p) { assert(!locked); return strdup(p); }
static char *vfs_get_fullpath(Node *n) { assert(!locked); return strdup(n->path); }
static UserInfo root_user = {}, login_user = {};
static UserInfo *current_user = &login_user;
static pcb_t kernel_group;
#include "permissions_api.inc"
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

    // Native and POSIX I/O use the same effective bits, including inherited descriptors.
    Node root{nullptr, file_dir, "/"}, ordinary{&root, 0, "/users/tester/a"};
    Node settings{&root, 0, "/system/config/usereg.dat"};
    custom(app.permission_user, XPERM_R);
    assert(permissions_file_access(&ordinary, nullptr, IME_FILE_READ));
    assert(!permissions_file_access(&ordinary, nullptr, IME_FILE_WRITE));
    assert(!permissions_file_access(&settings, nullptr, IME_FILE_READ));
    custom(app.permission_user, XPERM_ALL);
    assert(permissions_file_access(&settings, nullptr, IME_FILE_WRITE));
    custom(app.permission_user, 124);
    assert(!permissions_file_access(&settings, nullptr, IME_FILE_READ));
    assert(!permissions_file_access(nullptr, "/SYSTEM/CONFIG/usereg.dat", IME_FILE_WRITE));
    assert(permissions_file_access(nullptr, "/system/resources/image/background.png", IME_FILE_READ));
    assert(!permissions_file_access(nullptr, "/system/resources/image/background.png", IME_FILE_WRITE));
    custom(app.permission_user, XPERM_R | XPERM_W);
    Node home{&root, file_dir, "/users/tester"}; task.cwd = &home;
    assert(permissions_file_access(nullptr, "ordinary.txt", IME_FILE_WRITE));
    permissions_set_backend(false);
    assert(requests == nullptr && tail == nullptr && !permissions_modal_active());
}

int main() { tests(); puts("permission policy, FIFO, consent and lifecycle tests passed"); }
