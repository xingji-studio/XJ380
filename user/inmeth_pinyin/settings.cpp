#include <errno.h>
#include <x3api.h>
#include <xj380_i18n.h>

static HDLE window;
static bool running = true, redraw = true, confirm_clear;
static XImeU32 options = XIME_DATA_ENABLED | XIME_DATA_PUNCTUATION;
static int language;
static char status[160];
static UINT64 actions[32];
static unsigned action_read, action_write;

static char *tr(const char *zh, const char *en)
{
    return xj380_tr_lang(language, zh, en);
}

static XImeUserData request(unsigned operation)
{
    XImeUserData value = {};
    value.size = sizeof(value);
    value.version = XIME_ABI_V2;
    value.operation = operation;
    strcpy(value.id, "xingji.pinyin");
    return value;
}

static bool preferences(XImeUserData *value)
{
    *value = request(XIME_DATA_INFO);
    INT64 result = xapi_ImeUserData(value);
    if (result < 0)
    {
        snprintf(status, sizeof(status), "%s (%lld)",
                 tr("无法读取星际拼音设置", "Unable to load Pinyin settings"), result);
        return false;
    }
    options = value->flags & XIME_DATA_OPTIONS;
    return true;
}

static void toggle(unsigned flag)
{
    XImeUserData value;
    if (!preferences(&value)) return;
    value.operation = XIME_DATA_SET_OPTIONS;
    value.flags = options ^ flag;
    INT64 result = xapi_ImeUserData(&value);
    if (result == 0)
    {
        options = value.flags & XIME_DATA_OPTIONS;
        strcpy(status, tr("设置已保存，立即生效", "Saved. Changes take effect immediately."));
    }
    else
        snprintf(status, sizeof(status), "%s (%lld)", tr("保存失败，请刷新后重试", "Save failed. Refresh and retry."), result);
}

static void clear_learning()
{
    if (!confirm_clear)
    {
        confirm_clear = true;
        strcpy(status, tr("再次点击清除按钮以删除学习记录；设置开关会保留", "Click Clear again to erase learned words. Options stay."));
        return;
    }
    XImeUserData value;
    if (preferences(&value))
    {
        value.operation = XIME_DATA_CLEAR;
        INT64 result = xapi_ImeUserData(&value);
        if (result == 0) strcpy(status, tr("学习记录已清除", "Learned words have been cleared."));
        else snprintf(status, sizeof(status), "%s (%lld)", tr("清除失败", "Unable to clear learned words"), result);
    }
    confirm_clear = false;
}

static void switch_language()
{
    XImeState state = {};
    state.size = sizeof(state); state.version = XIME_ABI_VERSION;
    if (xapi_ImeGetState(&state) < 0 || strcmp(state.active, "xingji.pinyin"))
    {
        strcpy(status, tr("请先在控制中心切换到星际拼音", "Select Xingji Pinyin in Control Center first."));
        return;
    }
    XImeMode mode = {};
    mode.size = sizeof(mode); mode.version = XIME_ABI_VERSION;
    mode.mode = state.mode == XIME_MODE_CHINESE ? XIME_MODE_ENGLISH : XIME_MODE_CHINESE;
    INT64 result = xapi_ImeSetMode(&mode);
    if (result == 0) strcpy(status, tr("输入语言已切换，也可单按 Shift 切换", "Language switched. You can also tap Shift."));
    else snprintf(status, sizeof(status), "%s (%lld)", tr("无法切换输入语言", "Unable to switch input language"), result);
}

static void row(int y, const char *title, const char *description, unsigned id, unsigned flag)
{
    xapi_DrawMonoTextTop(window, 24, y, (char *)title, 0x172a3aff);
    xapi_DrawMonoTextTop(window, 24, y + 23, (char *)description, 0x667583ff);
    xapi_DeleteButton(window, id);
    xapi_Button(window, id, 520, y + 5, options & flag ? tr("已开启", "On") : tr("已关闭", "Off"));
}

static void draw()
{
    xapi_DrawRect(window, 0, 0, 639, 419, 0xf7f9fcff, true);
    xapi_DrawRect(window, 0, 0, 639, 71, 0x2474c6ff, true);
    xapi_DrawTextTop(window, 24, 12, tr("星际拼音设置", "Xingji Pinyin Settings"), 18, 0xffffffff);
    xapi_DrawMonoTextTop(window, 24, 50, tr("当前账户的输入偏好", "Input preferences for the current account"), 0xffffffff);
    row(92, tr("后续联想", "Next-word suggestions"),
        tr("默认关闭；开启后，在词语上屏后显示联想词", "Off by default. Suggest the next word after a commit."),
        1001, XIME_DATA_PREDICTION);
    row(154, tr("用户习惯学习", "Personal learning"),
        tr("根据选词调整排序；关闭后保留已有记录", "Adapt ranking to your choices. Off keeps learned words."), 1002, XIME_DATA_ENABLED);
    row(216, tr("中文标点", "Chinese punctuation"),
        tr("中文模式使用中文标点；英文模式始终直接输入", "Use Chinese punctuation in Chinese mode."), 1003, XIME_DATA_PUNCTUATION);
    const unsigned ids[] = {1004, 1005, 1006, 1007};
    for (unsigned id : ids) xapi_DeleteButton(window, id);
    xapi_ButtonEmp(window, 1004, 24, 284,
                   confirm_clear ? tr("确认清除", "Confirm clear") : tr("清除学习记录", "Clear learned words"));
    XImeState state = {};
    state.size = sizeof(state); state.version = XIME_ABI_VERSION;
    char *mode_label = tr("切换中 / 英", "Switch Chinese / English");
    if (xapi_ImeGetState(&state) == 0 && !strcmp(state.active, "xingji.pinyin"))
        mode_label = state.mode == XIME_MODE_CHINESE ? tr("中文 → English", "Chinese > English") :
                                                     tr("English → 中文", "English > Chinese");
    xapi_ButtonEmp(window, 1005, 210, 284, mode_label);
    xapi_ButtonEmp(window, 1006, 450, 284, tr("刷新", "Refresh"));
    xapi_Button(window, 1007, 538, 368, tr("关闭", "Close"));
    xapi_DrawMonoTextTop(window, 24, 332,
                   tr("单按 Shift 切换语言；大写锁定直接输入", "Tap Shift to switch languages. Caps Lock types directly."),
                   0x667583ff);
    xapi_DrawMonoTextTop(window, 24, 374, status, 0x172a3aff);
    xapi_RefreshWindow(window);
}

static void action(UINT64 high)
{
    if (high != 1004) confirm_clear = false;
    if (high == 1001) toggle(XIME_DATA_PREDICTION);
    else if (high == 1002) toggle(XIME_DATA_ENABLED);
    else if (high == 1003) toggle(XIME_DATA_PUNCTUATION);
    else if (high == 1004) clear_learning();
    else if (high == 1005) switch_language();
    else if (high == 1006)
    {
        XImeUserData value;
        if (preferences(&value)) strcpy(status, tr("已刷新", "Refreshed."));
    }
    else if (high == 1007) { running = false; xapi_CloseWindow(window); return; }
    redraw = true;
}

static void message(UINT64 type, UINT64 high, UINT64)
{
    if (type != MSG_CRL) return;
    // Window callbacks run on a message thread. Apply preferences and render
    // on the main thread so status/options cannot change halfway through draw.
    unsigned write = __atomic_load_n(&action_write, __ATOMIC_RELAXED);
    unsigned next = (write + 1) % 32;
    while (next == __atomic_load_n(&action_read, __ATOMIC_ACQUIRE)) xapi_Sleep(1);
    actions[write] = high;
    __atomic_store_n(&action_write, next, __ATOMIC_RELEASE);
}

int main()
{
    language = xj380_read_language();
    // Enumeration initializes/provisions the registry even before a text field
    // has focused. Settings cannot register their own executable as an engine.
    XImeList list = {};
    list.size = sizeof(list); list.version = XIME_ABI_VERSION;
    xapi_ImeEnum(&list);
    XImeUserData value;
    if (preferences(&value)) strcpy(status, tr("就绪", "Ready."));
    XWINDOW definition = {};
    definition.title = tr("星际拼音设置", "Xingji Pinyin Settings");
    definition.width = 640; definition.height = 420; definition.sets = XWIN_NORMAL;
    xapi_CreateWindow(&window, &definition);
    SetMsgPrcor(window, message);
    while (running)
    {
        unsigned read = __atomic_load_n(&action_read, __ATOMIC_RELAXED);
        while (running && read != __atomic_load_n(&action_write, __ATOMIC_ACQUIRE))
        {
            UINT64 id = actions[read];
            read = (read + 1) % 32;
            __atomic_store_n(&action_read, read, __ATOMIC_RELEASE);
            action(id);
        }
        if (!running) break;
        if (redraw) { redraw = false; draw(); }
        xapi_Sleep(16);
    }
    return 0;
}
