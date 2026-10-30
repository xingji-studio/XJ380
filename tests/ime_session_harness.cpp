// Run the production manager against host task, clock, loader and user-copy
// adapters. No GUI or scheduler behavior is simulated by these tests.
#include "ime_internal.h"
#include <user/process_launch.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <errno.h>
#include <syscall/pxapi.h>
#include <user/user.h>

static process_control_block application = {}, engine = {}, manager = {};
static thread_control_block  application_task = {}, engine_task = {}, manager_task = {};
static tcb_t                 current = &application_task;
static uint64_t              ticks   = 1;
static ImeRegistry           saved;
static bool                  fail_save;
static const char IME_PINYIN_ID[] = "xingji.pinyin";
static const char IME_PINYIN_ENGINE[] = "/apps/xingji-pinyin/inmeth_pinyin.elf";
static const char IME_PINYIN_SETTINGS[] = "/apps/xingji-pinyin/settings.elf";
static const ImeProviderPolicy test_providers[] = {
    {IME_PINYIN_ID, IME_PINYIN_ENGINE, IME_PINYIN_SETTINGS, NULL, 24, 17},
    {"vendor.pinyin", "/apps/pinyin/pinyin.elf", "/apps/vendor-settings/vendor-settings.elf", NULL, 128, 129},
};
static const ImePlatform test_platform = {};
const ImePlatform *ime_platform() { return &test_platform; }
const ImeProviderPolicy *ime_provider(const char *id) {
    for (const auto &p : test_providers) if (!strcmp(id, p.id)) return &p;
    return nullptr;
}
const ImeProviderPolicy *ime_settings_provider(const char *executable) {
    for (const auto &p : test_providers) if (executable && !strcmp(executable, p.settings)) return &p;
    return nullptr;
}
bool                         ime_test_abandoned, ime_test_aborted;

static UserInfo user = {"test-user"};
UserInfo *current_user = &user;
bool user_session_is_ready() { return true; }
void ime_user_store_initialize() {}
void ime_user_store_process_exit(pcb_t) {}
int64_t ime_user_store_syscall(uint64_t) { return -EPERM; }

tcb_t get_current_task()
{
    return current;
}
uint64_t nanoTime()
{
    return ticks;
}
int ime_config_load(ImeRegistry *out)
{
    *out = saved;
    return 0;
}
int ime_config_save(const ImeRegistry *value)
{
    if (fail_save) return -EIO;
    saved = *value;
    return 0;
}
bool ime_valid_id(const char *id)
{
    return id[0] && memchr(id, 0, XIME_ID_BYTES) && !strchr(id, '/');
}
char *normalize_path(const char *path)
{
    return strdup(path);
}
vfs_node_t vfs_open(const char *path)
{
    (void)path;
    return nullptr;
}
int vfs_close(vfs_node_t)
{
    return 0;
}
int create_user_process_from_file(char *, pcb_t, char **)
{
    engine          = {};
    engine.pid      = 2;
    engine.exe_path = (char *)"/apps/pinyin/pinyin.elf";
    ime_process_loaded(&engine);
    return 2;
}

int create_user_process_with_options(char *path, pcb_t parent, char **argv, const ProcessLaunchOptions &options)
{
    assert(options.credentials == XPCS_SESSION || options.credentials == XPCS_VISITOR ||
           options.credentials == XPCS_INHERIT);
    return create_user_process_from_file(path, parent, argv);
}

template <class T>
static T request()
{
    T value       = {};
    value.size    = sizeof(value);
    value.version = XIME_ABI_VERSION;
    return value;
}

template <class T>
static int64_t call(uint64_t number, T *value)
{
    return ime_syscall(number, (uint64_t)value);
}

static XImeEvent next_event()
{
    current    = &engine_task;
    auto event = request<XImeEvent>();
    assert(call(XAPI_IME_GET_EVENT, &event) == 0);
    return event;
}

static XImeReply reply_to(const XImeEvent &event, uint32_t action, const char *text = "")
{
    auto reply     = request<XImeReply>();
    reply.session  = event.session;
    reply.context  = event.context;
    reply.sequence = event.sequence;
    reply.action   = action;
    strcpy(reply.text, text);
    return reply;
}

static void activate()
{
    current     = &manager_task;
    auto select = request<XImeSelect>();
    strcpy(select.id, "vendor.pinyin");
    assert(call(XAPI_IME_SET_ACTIVE, &select) == 0);
    ime_service();
    current      = &engine_task;
    auto session = request<XImeSession>();
    assert(call(XAPI_IME_ATTACH, &session) == 0);
    assert(call(XAPI_IME_ATTACH, &session) == -EBUSY);
    assert(next_event().kind == XIME_EVENT_RESET);
}

int main()
{
    application.pid               = 3;
    application.exe_path          = (char *)"/apps/other/other.elf";
    application_task.parent_group = &application;
    application_task.tid          = 30;
    engine_task.parent_group      = &engine;
    engine_task.tid               = 20;
    manager.pid                   = 4;
    manager.ime_role              = 2;
    manager_task.parent_group     = &manager;
    saved.provisioned             = true;
    saved.count                   = 1;
    saved.mode                    = XIME_MODE_CHINESE;
    strcpy(saved.active, "vendor.pinyin");
    strcpy(saved.entries[0].id, "vendor.pinyin");
    strcpy(saved.entries[0].name, "拼音");
    strcpy(saved.entries[0].executable, "/apps/pinyin/pinyin.elf");
    ime_initialize();
    ime_enable();
    ime_service();
    assert(application_task.ime_launch_role == 0);

    auto session = request<XImeSession>();
    assert(call(XAPI_IME_ATTACH, &session) == -EPERM);
    auto select = request<XImeSelect>();
    assert(call(XAPI_IME_SET_ACTIVE, &select) == -EPERM);
    assert(ime_syscall(XAPI_IME_REGISTER, 0) == -EFAULT);
    auto registration = request<XImeRegistration>();
    strcpy(registration.id, "other.ime");
    strcpy(registration.name, "Other");
    assert(call(XAPI_IME_REGISTER, &registration) == 0);
    assert(call(XAPI_IME_REGISTER, &registration) == 0);
    strcpy(registration.name, "Replaced");
    assert(call(XAPI_IME_REGISTER, &registration) == -EEXIST);
    strcpy(registration.id, "another.ime");
    assert(call(XAPI_IME_REGISTER, &registration) == -EEXIST);
    assert(saved.count == 2 && !strcmp(saved.active, "vendor.pinyin"));
    current = &engine_task;
    assert(call(XAPI_IME_ATTACH, &session) == 0);
    assert(next_event().kind == XIME_EVENT_RESET);

    ImeFocus focus = {};
    focus.pid      = application.pid;
    focus.tid      = application_task.tid;
    focus.window   = 42;
    focus.control  = 1;
    focus.callback = 100;
    focus.flags    = XIME_CONTEXT_ENABLED | XIME_CONTEXT_PASSWORD;
    ime_set_focus(&focus);
    assert(!ime_filter_message(MSG_CHAR, 'p', 100, &application_task));
    focus.flags = XIME_CONTEXT_ENABLED;
    ime_set_focus(&focus);
    assert(next_event().kind == XIME_EVENT_RESET);
    assert(!ime_filter_message(MSG_CHAR, 'x', 99, &application_task));
    assert(ime_filter_message(MSG_CHAR, 'n', 100, &application_task));
    auto event   = next_event();
    auto pending = request<XImeEvent>();
    assert(call(XAPI_IME_GET_EVENT, &pending) == -EAGAIN);
    auto reply = reply_to(event, XIME_REPLY_COMMIT_UTF8, "你好😀");
    current    = &application_task;
    assert(call(XAPI_IME_REPLY_EVENT, &reply) == -EPERM);
    current = &engine_task;
    ++reply.sequence;
    assert(call(XAPI_IME_REPLY_EVENT, &reply) == -ESTALE);
    --reply.sequence;
    ++reply.context;
    assert(call(XAPI_IME_REPLY_EVENT, &reply) == -EINVAL);
    --reply.context;
    strcpy(reply.text, "\xed\xa0\x80");
    assert(call(XAPI_IME_REPLY_EVENT, &reply) == -EINVAL);
    strcpy(reply.text, "\n");
    assert(call(XAPI_IME_REPLY_EVENT, &reply) == -EINVAL);
    strcpy(reply.text, "你好😀");
    auto ui     = request<XImeUi>();
    ui.session  = event.session;
    ui.context  = event.context;
    ui.sequence = event.sequence;
    assert(call(XAPI_IME_UPDATE_UI, &ui) == 0);
    assert(call(XAPI_IME_REPLY_EVENT, &reply) == 0);
    assert(call(XAPI_IME_REPLY_EVENT, &reply) == -ESTALE);
    assert(call(XAPI_IME_UPDATE_UI, &ui) == -ESTALE);
    ImeDelivery delivery = {};
    for (uint64_t value : {0xa0bde4ULL, 0xbda5e5ULL, 0x80989ff0ULL})
    {
        assert(ime_take_delivery(&delivery));
        assert(delivery.message == MSG_CHAR && delivery.value == value);
        assert(delivery.target.window == 42 && delivery.target.pid == application.pid);
    }
    assert(!ime_take_delivery(&delivery));

    assert(ime_filter_message(MSG_CHAR, 'a', 100, &application_task));
    event = next_event();
    reply = reply_to(event, XIME_REPLY_COMMIT_UTF8, "错");
    ++focus.control;
    ime_set_focus(&focus);
    assert(call(XAPI_IME_REPLY_EVENT, &reply) == -EINVAL);
    assert(!ime_take_delivery(&delivery));
    assert(next_event().kind == XIME_EVENT_RESET);

    // Fill the queue without polling: all originals, including the overflow
    // trigger, must emerge in order. Late engine replies lose authorization.
    for (unsigned i = 0; i < 128; ++i)
        assert(ime_filter_message(MSG_CHAR, 32 + i, 100, &application_task));
    assert(call(XAPI_IME_REPLY_EVENT, &reply) == -EPERM);
    for (unsigned i = 0; i < 128; ++i)
    {
        assert(ime_take_delivery(&delivery));
        assert(delivery.value == 32 + i);
    }
    assert(!ime_take_delivery(&delivery));
    assert(!ime_filter_message(MSG_CHAR, 'z', 100, &application_task));

    activate();
    assert(ime_filter_message(MSG_CHAR, 'x', 100, &application_task));
    event = next_event();
    reply = reply_to(event, XIME_REPLY_COMMIT_UTF8, "你好");
    assert(call(XAPI_IME_REPLY_EVENT, &reply) == 0);
    assert(ime_take_delivery(&delivery) && delivery.value == 0xa0bde4);
    assert(ime_filter_message(MSG_CHAR, 'y', 100, &application_task));
    ticks += 2000000001ULL;
    ime_service();
    assert(ime_take_delivery(&delivery) && delivery.value == 0xbda5e5);
    assert(ime_take_delivery(&delivery) && delivery.value == 'y');
    assert(!ime_take_delivery(&delivery));
    assert(call(XAPI_IME_REPLY_EVENT, &reply) == -EPERM);

    activate();
    assert(ime_filter_message(MSG_CHAR, 'e', 100, &application_task));
    ime_process_exit(&engine);
    assert(engine.ime_role == 0);
    assert(ime_take_delivery(&delivery) && delivery.value == 'e');
    assert(!ime_take_delivery(&delivery));
    current    = &application_task;
    auto state = request<XImeState>();
    assert(call(XAPI_IME_GET_STATE, &state) == 0 && !state.attached);
    fail_save = true;
    current   = &manager_task;
    assert(call(XAPI_IME_SET_ACTIVE, &select) == -EIO);
    assert(call(XAPI_IME_GET_STATE, &state) == 0 && !strcmp(state.active, "vendor.pinyin"));
    fail_save = false;
    activate();
    assert(ime_filter_message(MSG_CHAR, 'r', 100, &application_task));
    ime_test_abandoned = true;
    current = &application_task;
    assert(call(XAPI_IME_GET_STATE, &state) == 0 && !state.attached);
    assert(!strcmp(state.active, "vendor.pinyin"));
    assert(ime_take_delivery(&delivery) && delivery.value == 'r');
    assert(!ime_take_delivery(&delivery));
    activate();
    assert(ime_filter_message(MSG_CHAR, 's', 100, &application_task));
    ime_test_aborted = true;
    ime_process_exit(&manager);
    current = &application_task;
    assert(call(XAPI_IME_GET_STATE, &state) == 0 && !state.attached);
    assert(ime_take_delivery(&delivery) && delivery.value == 's');
    assert(!ime_take_delivery(&delivery));
    manager.ime_role = 2; // Recreate the manager role after the preceding exit test.
    strcpy(select.id, "vendor.pinyin");
    // V2 negotiation is per session, with V1 calls still validated at their
    // original size. Long commits are delivered as complete UTF-8 messages.
    current = &manager_task;
    assert(call(XAPI_IME_SET_ACTIVE, &select) == 0);
    ime_service();
    current = &engine_task;
    auto v2session = request<XImeSessionV2>(); v2session.version = XIME_ABI_V2;
    assert(call(XAPI_IME_ATTACH, &v2session) == 0 && v2session.page_size == 9);
    auto get_v2 = [&]() {
        auto value = request<XImeEventV2>(); value.version = XIME_ABI_V2;
        assert(call(XAPI_IME_GET_EVENT, &value) == 0); return value;
    };
    assert(get_v2().kind == XIME_EVENT_RESET);
    auto legacy_event = request<XImeEvent>();
    assert(call(XAPI_IME_GET_EVENT, &legacy_event) == -EINVAL);
    assert(ime_filter_message(MSG_CHAR, 'p', 100, &application_task));
    auto v2event = get_v2();
    auto v2ui = request<XImeUiV2>(); v2ui.version = XIME_ABI_V2;
    v2ui.session = v2event.session; v2ui.context = v2event.context; v2ui.sequence = v2event.sequence;
    v2ui.visible = 1; v2ui.count = 2; v2ui.page_size = 9; v2ui.revision = 77; v2ui.flags = XIME_UI_NEXT;
    strcpy(v2ui.candidates[0], "完整候选"); strcpy(v2ui.candidates[1], "第二项");
    assert(call(XAPI_IME_UPDATE_UI, &v2ui) == 0);
    ime_ui_action(XIME_EVENT_PAGE, 1, 76, v2event.context); // Stale displayed page.
    auto v2reply = request<XImeReplyV2>(); v2reply.version = XIME_ABI_V2;
    v2reply.session = v2event.session; v2reply.context = v2event.context; v2reply.sequence = v2event.sequence;
    v2reply.action = XIME_REPLY_COMMIT_UTF8;
    for (unsigned i = 0; i < 100; ++i) strcat(v2reply.text, "中");
    assert(strlen(v2reply.text) > XIME_TEXT_BYTES);
    assert(call(XAPI_IME_REPLY_EVENT, &v2reply) == 0);
    unsigned characters = 0;
    while (ime_take_delivery(&delivery)) { assert(delivery.value == 0xadb8e4); ++characters; }
    assert(characters == 100);
    auto none = request<XImeEventV2>(); none.version = XIME_ABI_V2;
    assert(call(XAPI_IME_GET_EVENT, &none) == -EAGAIN);
    ime_ui_action(XIME_EVENT_PAGE, 1, 77, v2event.context);
    auto page_event = get_v2();
    assert(page_event.kind == XIME_EVENT_PAGE && page_event.revision == 77 && page_event.value == 1);
    v2reply.sequence = page_event.sequence; v2reply.action = XIME_REPLY_CONSUMED; v2reply.text[0] = 0;
    assert(call(XAPI_IME_REPLY_EVENT, &v2reply) == 0);
    assert(!ime_take_delivery(&delivery));
    auto data = request<XImeUserData>(); data.version = XIME_ABI_V2; data.session = v2session.session;
    data.operation = XIME_DATA_SAVE;
    ImeUserIdentity identity = {};
    assert(ime_user_authorize(&data, &identity) == 0 && !strcmp(identity.user, "test-user"));
    strcpy(data.id, "another.engine"); assert(ime_user_authorize(&data, &identity) < 0); data.id[0] = 0;
    current = &application_task; assert(ime_user_authorize(&data, &identity) == -EPERM);
    current = &manager_task; assert(ime_user_authorize(&data, &identity) == -EPERM);
    data.operation = XIME_DATA_CLEAR; assert(ime_user_authorize(&data, &identity) == -EPERM);
    current = &engine_task;
    data.operation = XIME_DATA_SET_OPTIONS; assert(ime_user_authorize(&data, &identity) == -EPERM);

    // Shift itself reaches the app, but only a standalone release reaches the
    // engine, even in English. Its derived TAP bit cannot be supplied as a
    // physical keyboard modifier, and a focus change cancels the gesture.
    auto tap_shift = [&]() {
        ime_set_modifiers(XIME_MOD_SHIFT);
        assert(!ime_filter_message(MSG_KEYDOWN, XIME_KEY_SHIFT, 100, &application_task));
        assert(!ime_filter_message(MSG_SPCHAR, XIME_KEY_SHIFT, 100, &application_task));
        ime_set_modifiers(0);
        assert(ime_filter_message(MSG_KEYUP, XIME_KEY_SHIFT, 100, &application_task));
        auto key = get_v2();
        assert(key.message == MSG_KEYUP && (key.modifiers & XIME_MOD_SHIFT_TAP));
        return key;
    };
    auto finish_switch = [&](const XImeEventV2 &key, uint32_t mode, const char *text = "") {
        auto set = request<XImeMode>(); set.session = key.session; set.mode = mode;
        assert(call(XAPI_IME_SET_MODE, &set) == 0);
        v2ui.sequence = key.sequence; v2ui.visible = v2ui.count = v2ui.flags = 0; ++v2ui.revision;
        assert(call(XAPI_IME_UPDATE_UI, &v2ui) == 0);
        v2reply.sequence = key.sequence;
        v2reply.action = text[0] ? XIME_REPLY_COMMIT_UTF8 : XIME_REPLY_PASS;
        strcpy(v2reply.text, text);
        assert(call(XAPI_IME_REPLY_EVENT, &v2reply) == 0);
    };
    ImeModeNotice notice = {};
    assert(!ime_snapshot_mode_notice(&notice));
    auto shift = tap_shift();
    finish_switch(shift, XIME_MODE_ENGLISH, "ni");
    assert(ime_take_delivery(&delivery) && delivery.message == MSG_CHAR && delivery.value == 'n');
    assert(ime_take_delivery(&delivery) && delivery.message == MSG_CHAR && delivery.value == 'i');
    assert(ime_take_delivery(&delivery) && delivery.message == MSG_KEYUP && delivery.value == XIME_KEY_SHIFT);
    assert(!ime_take_delivery(&delivery));
    assert(ime_snapshot_mode_notice(&notice) && notice.mode == XIME_MODE_ENGLISH);
    ++focus.x; ++focus.y; ime_set_focus(&focus);
    assert(ime_snapshot_mode_notice(&notice) && notice.x == focus.x && notice.y == focus.y);
    for (uint64_t key : {'a', ',', '.', '?', ' '})
    {
        assert(!ime_filter_message(MSG_KEYDOWN, key, 100, &application_task));
        assert(!ime_filter_message(MSG_CHAR, key, 100, &application_task));
        assert(!ime_filter_message(MSG_KEYUP, key, 100, &application_task));
    }
    // An ordinary Shift chord, including navigation, must never toggle.
    for (uint64_t key : {uint64_t('A'), uint64_t(155)})
    {
        ime_set_modifiers(XIME_MOD_SHIFT);
        assert(!ime_filter_message(MSG_KEYDOWN, XIME_KEY_SHIFT, 100, &application_task));
        assert(!ime_filter_message(MSG_KEYDOWN, key, 100, &application_task));
        assert(!ime_filter_message(MSG_KEYUP, key, 100, &application_task));
        ime_set_modifiers(0);
        assert(!ime_filter_message(MSG_KEYUP, XIME_KEY_SHIFT, 100, &application_task));
    }
    ime_set_modifiers(XIME_MOD_SHIFT);
    assert(!ime_filter_message(MSG_KEYDOWN, XIME_KEY_SHIFT, 100, &application_task));
    ime_set_modifiers(XIME_MOD_SHIFT | XIME_MOD_CTRL);
    assert(!ime_filter_message(MSG_KEYDOWN, 134, 100, &application_task));
    assert(!ime_filter_message(MSG_KEYUP, 134, 100, &application_task));
    ime_set_modifiers(0);
    assert(!ime_filter_message(MSG_KEYUP, XIME_KEY_SHIFT, 100, &application_task));
    assert(!ime_filter_message(MSG_KEYDOWN, 'a', 100, &application_task));
    ime_set_modifiers(XIME_MOD_SHIFT);
    assert(!ime_filter_message(MSG_KEYDOWN, XIME_KEY_SHIFT, 100, &application_task));
    ime_set_modifiers(0);
    assert(!ime_filter_message(MSG_KEYUP, XIME_KEY_SHIFT, 100, &application_task));
    assert(!ime_filter_message(MSG_KEYUP, 'a', 100, &application_task));
    // A repeated/second Shift press is not a standalone tap either.
    ime_set_modifiers(XIME_MOD_SHIFT);
    assert(!ime_filter_message(MSG_KEYDOWN, XIME_KEY_SHIFT, 100, &application_task));
    assert(!ime_filter_message(MSG_KEYDOWN, XIME_KEY_SHIFT, 100, &application_task));
    ime_set_modifiers(0);
    assert(!ime_filter_message(MSG_KEYUP, XIME_KEY_SHIFT, 100, &application_task));
    ime_set_modifiers(XIME_MOD_SHIFT_TAP);
    assert(!ime_filter_message(MSG_KEYUP, XIME_KEY_SHIFT, 100, &application_task));
    assert(call(XAPI_IME_GET_EVENT, &none) == -EAGAIN);
    ticks += 900000001ULL;
    assert(!ime_snapshot_mode_notice(&notice));
    auto set = request<XImeMode>(); set.session = shift.session; set.mode = XIME_MODE_CHINESE;
    fail_save = true;
    assert(call(XAPI_IME_SET_MODE, &set) == -EIO && !ime_snapshot_mode_notice(&notice));
    fail_save = false;
    shift = tap_shift();
    // Keys immediately after the release stay ordered behind the switch.
    assert(ime_filter_message(MSG_CHAR, 'a', 100, &application_task));
    finish_switch(shift, XIME_MODE_CHINESE);
    assert(ime_take_delivery(&delivery) && delivery.message == MSG_KEYUP);
    assert(ime_snapshot_mode_notice(&notice) && notice.mode == XIME_MODE_CHINESE);
    auto after_switch = get_v2();
    assert(after_switch.value == 'a' && !(after_switch.modifiers & XIME_MOD_SHIFT_TAP));
    v2reply.sequence = after_switch.sequence; v2reply.action = XIME_REPLY_CONSUMED;
    assert(call(XAPI_IME_REPLY_EVENT, &v2reply) == 0);
    assert(!ime_take_delivery(&delivery));
    ime_set_modifiers(XIME_MOD_SHIFT);
    assert(!ime_filter_message(MSG_KEYDOWN, XIME_KEY_SHIFT, 100, &application_task));
    ++focus.control; ime_set_focus(&focus);
    assert(!ime_snapshot_mode_notice(&notice));
    ime_set_modifiers(0);
    assert(!ime_filter_message(MSG_KEYUP, XIME_KEY_SHIFT, 100, &application_task));
    assert(get_v2().kind == XIME_EVENT_RESET);
    focus.flags |= XIME_CONTEXT_PASSWORD; ime_set_focus(&focus);
    ime_set_modifiers(XIME_MOD_SHIFT);
    assert(!ime_filter_message(MSG_KEYDOWN, XIME_KEY_SHIFT, 100, &application_task));
    ime_set_modifiers(0);
    assert(!ime_filter_message(MSG_KEYUP, XIME_KEY_SHIFT, 100, &application_task));
    assert(!ime_snapshot_mode_notice(&notice));
    strcpy(user.name, "another-account"); assert(ime_user_authorize(&data, &identity) == -EPERM);
    strcpy(user.name, "test-user");
    process_control_block settings = {};
    settings.pid = 8; settings.exe_path = (char *)IME_PINYIN_SETTINGS;
    ime_process_loaded(&settings);
    assert(settings.ime_role == 3);
    thread_control_block settings_task = {}; settings_task.parent_group = &settings;
    current = &settings_task;
    data = request<XImeUserData>(); data.version = XIME_ABI_V2;
    strcpy(data.id, "vendor.pinyin");
    data.operation = XIME_DATA_CLEAR;
    assert(ime_user_authorize(&data, &identity) == -EPERM);
    current = &application_task;
    auto pinyin_registration = request<XImeRegistration>();
    strcpy(pinyin_registration.id, IME_PINYIN_ID); strcpy(pinyin_registration.name, "星际拼音");
    assert(call(XAPI_IME_REGISTER, &pinyin_registration) == -EPERM);
    application.exe_path = (char *)IME_PINYIN_ENGINE;
    assert(call(XAPI_IME_REGISTER, &pinyin_registration) == 0);
    application.exe_path = (char *)"/apps/other/other.elf";
    assert(application.ime_role == 0);
    current = &settings_task;
    data.id[0] = 0; data.operation = XIME_DATA_INFO;
    assert(ime_user_authorize(&data, &identity) == 0 && !strcmp(identity.id, IME_PINYIN_ID));
    data.operation = XIME_DATA_SET_OPTIONS;
    assert(ime_user_authorize(&data, &identity) == 0);
    data.operation = XIME_DATA_CLEAR;
    assert(ime_user_authorize(&data, &identity) == 0);
    for (unsigned operation : {XIME_DATA_LOAD, XIME_DATA_SAVE, XIME_DATA_STATUS})
    {
        data.operation = operation; assert(ime_user_authorize(&data, &identity) == -EPERM);
    }
    assert(call(XAPI_IME_SET_ACTIVE, &select) == -EPERM);
    set.mode = XIME_MODE_ENGLISH;
    assert(call(XAPI_IME_SET_MODE, &set) == -EPERM); // Another IME is active.
    current = &manager_task;
    assert(call(XAPI_IME_SET_MODE, &set) == -EPERM); // Registry management is not an engine preference role.
    current = &settings_task;
    settings.exe_path = (char *)"/apps/copy-of-settings/copy-of-settings.elf";
    data.operation = XIME_DATA_INFO;
    assert(ime_user_authorize(&data, &identity) == -EPERM);
    settings.exe_path = (char *)IME_PINYIN_SETTINGS;
    // A second provider gets exactly the same generic own-settings authority.
    settings.exe_path = (char *)"/apps/vendor-settings/vendor-settings.elf";
    ime_process_loaded(&settings);
    assert(settings.ime_role == 3);
    data.id[0] = 0;
    assert(ime_user_authorize(&data, &identity) == 0 && !strcmp(identity.id, "vendor.pinyin"));
    strcpy(data.id, IME_PINYIN_ID);
    assert(ime_user_authorize(&data, &identity) == -EPERM);
    puts("IME roles, replies, focus, UTF-8, overflow, timeout, exit and abandoned-owner tests passed");
}
