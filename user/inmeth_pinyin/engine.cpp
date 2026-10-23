#include "engine.h"
#include "dictionary.generated.h"
#include <ime_utf8.h>
#include <string.h>

struct Phrase
{
    const char *key;
    const char *text;
};
// Small built-in phrase vocabulary. Single-character coverage comes from the
// pinned Unicode pronunciation data; no network service is used at runtime.
static const Phrase phrases[] = {
    {"nihao",        "你好"      },
    {"nihaoma",      "你好吗"   },
    {"ninhao",       "您好"      },
    {"xiexie",       "谢谢"      },
    {"zaijian",      "再见"      },
    {"duibuqi",      "对不起"   },
    {"meiguanxi",    "没关系"   },
    {"bukeqi",       "不客气"   },
    {"zhongguo",     "中国"      },
    {"zhongwen",     "中文"      },
    {"yingwen",      "英文"      },
    {"hanyu",        "汉语"      },
    {"pinyin",       "拼音"      },
    {"shurufa",      "输入法"   },
    {"shuru",        "输入"      },
    {"shuchu",       "输出"      },
    {"xingji",       "星际"      },
    {"xitong",       "系统"      },
    {"caozuoxitong", "操作系统"},
    {"jisuanji",     "计算机"   },
    {"diannao",      "电脑"      },
    {"jianpan",      "键盘"      },
    {"shubiao",      "鼠标"      },
    {"chuangkou",    "窗口"      },
    {"chengxu",      "程序"      },
    {"wenjian",      "文件"      },
    {"wenjianjia",   "文件夹"   },
    {"wenben",       "文本"      },
    {"bianji",       "编辑"      },
    {"baocun",       "保存"      },
    {"quxiao",       "取消"      },
    {"queding",      "确定"      },
    {"dakai",        "打开"      },
    {"guanbi",       "关闭"      },
    {"shanchu",      "删除"      },
    {"fuzhi",        "复制"      },
    {"zhantie",      "粘贴"      },
    {"shezhi",       "设置"      },
    {"guanli",       "管理"      },
    {"zhuce",        "注册"      },
    {"anzhuang",     "安装"      },
    {"gengxin",      "更新"      },
    {"xuanze",       "选择"      },
    {"houxuan",      "候选"      },
    {"qiehuan",      "切换"      },
    {"anquan",       "安全"      },
    {"ceshi",        "测试"      },
    {"wangluo",      "网络"      },
    {"lianjie",      "连接"      },
    {"denglu",       "登录"      },
    {"tuichu",       "退出"      },
    {"yonghu",       "用户"      },
    {"mima",         "密码"      },
    {"shijian",      "时间"      },
    {"riqi",         "日期"      },
    {"jintian",      "今天"      },
    {"mingtian",     "明天"      },
    {"zuotian",      "昨天"      },
    {"xianzai",      "现在"      },
    {"tianqi",       "天气"      },
    {"shijie",       "世界"      },
    {"renmin",       "人民"      },
    {"gongzuo",      "工作"      },
    {"xuexi",        "学习"      },
    {"xuexiao",      "学校"      },
    {"shenghuo",     "生活"      },
    {"pengyou",      "朋友"      },
    {"women",        "我们"      },
    {"nimen",        "你们"      },
    {"tamen",        "他们"      },
    {"zhege",        "这个"      },
    {"nage",         "那个"      },
    {"weishenme",    "为什么"   },
    {"shenme",       "什么"      },
    {"zenme",        "怎么"      },
    {"keyi",         "可以"      },
    {"xihuan",       "喜欢"      },
    {"gaoxing",      "高兴"      },
    {"huanying",     "欢迎"      },
    {"beijing",      "北京"      },
    {"shanghai",     "上海"      },
    {"guangzhou",    "广州"      },
    {"shenzhen",     "深圳"      },
};

PinyinEngine::PinyinEngine()
    : composition{}, mode(XIME_MODE_CHINESE), page(0), consumed(0), suppress_space(false), consumed_keys{}
{
}

static void append(char *dst, const char *src)
{
    size_t used = strlen(dst), count = strlen(src);
    if (used + count < XIME_TEXT_BYTES) memcpy(dst + used, src, count + 1);
}

void PinyinEngine::candidates(XImeUi *ui)
{
    ui->count    = 0;
    ui->selected = 0;
    ui->page     = page;
    strcpy(ui->preedit, composition);
    ui->visible = composition[0] != 0;
    consumed    = 0;
    if (!composition[0]) return;
    size_t longest = 0;
    for (const Phrase &phrase : phrases)
    {
        size_t n = strlen(phrase.key);
        if (n > longest && !strncmp(composition, phrase.key, n)) longest = n;
    }
    for (const PinyinSyllable &syllable : pinyin_syllables)
    {
        size_t n = strlen(syllable.key);
        if (n > longest && !strncmp(composition, syllable.key, n)) longest = n;
    }
    consumed      = (uint32_t)longest;
    uint32_t skip = page * XIME_MAX_CANDIDATES;
    for (const Phrase &phrase : phrases)
    {
        if (strlen(phrase.key) != longest || strncmp(composition, phrase.key, longest)) continue;
        if (skip)
        {
            --skip;
            continue;
        }
        if (ui->count < XIME_MAX_CANDIDATES) strcpy(ui->candidates[ui->count++], phrase.text);
    }
    for (const PinyinSyllable &syllable : pinyin_syllables)
    {
        if (!longest || strlen(syllable.key) != longest || strncmp(composition, syllable.key, longest)) continue;
        for (const char *p = syllable.characters; *p && ui->count < XIME_MAX_CANDIDATES;)
        {
            size_t n = ime_utf8_scalar_bytes(p, 4);
            if (!n) break;
            if (skip)
                --skip;
            else
            {
                memcpy(ui->candidates[ui->count], p, n);
                ui->candidates[ui->count++][n] = 0;
            }
            p += n;
        }
    }
    if (!ui->count && page)
    {
        --page;
        candidates(ui);
    }
}

void PinyinEngine::process(const XImeEvent &event, XImeReply *reply, XImeUi *ui, bool *mode_changed)
{
    memset(reply, 0, sizeof(*reply));
    memset(ui, 0, sizeof(*ui));
    reply->size     = sizeof(*reply);
    reply->version  = XIME_ABI_VERSION;
    reply->session  = event.session;
    reply->sequence = event.sequence;
    reply->context  = event.context;
    reply->action   = XIME_REPLY_PASS;
    ui->size        = sizeof(*ui);
    ui->version     = XIME_ABI_VERSION;
    ui->session     = event.session;
    ui->sequence    = event.sequence;
    ui->context     = event.context;
    *mode_changed   = false;
    if (event.kind == XIME_EVENT_RESET)
    {
        composition[0] = 0;
        page           = 0;
        mode           = event.mode;
        suppress_space = false;
        memset(consumed_keys, 0, sizeof(consumed_keys));
        return;
    }
    candidates(ui);
    uint64_t key = event.value;
    bool toggle = (event.modifiers & XIME_MOD_CTRL) && !(event.modifiers & (XIME_MOD_ALT | XIME_MOD_WIN)) && key == ' ';
    if (toggle && event.message == 10) // MSG_KEYDOWN
    {
        mode           = mode == XIME_MODE_CHINESE ? XIME_MODE_ENGLISH : XIME_MODE_CHINESE;
        *mode_changed  = true;
        suppress_space = true;
        append(reply->text, composition);
        composition[0] = 0;
        page           = 0;
        reply->action  = reply->text[0] ? XIME_REPLY_COMMIT_UTF8 : XIME_REPLY_CONSUMED;
    }
    else if (toggle || (suppress_space && key == ' '))
    {
        reply->action = XIME_REPLY_CONSUMED;
        if (event.message == 9) suppress_space = false;
    }
    else if (event.message == 9 && key < 256 && consumed_keys[key])
    {
        consumed_keys[key] = false;
        reply->action      = XIME_REPLY_CONSUMED;
    }
    else if (event.kind == XIME_EVENT_CANDIDATE)
    {
        if (key < ui->count)
        {
            append(reply->text, ui->candidates[key]);
            memmove(composition, composition + consumed, strlen(composition + consumed) + 1);
            while (composition[0] == '\'')
                memmove(composition, composition + 1, strlen(composition));
            page = 0;
        }
        reply->action = reply->text[0] ? XIME_REPLY_COMMIT_UTF8 : XIME_REPLY_CONSUMED;
    }
    else if (mode == XIME_MODE_ENGLISH || (event.modifiers & XIME_MOD_CAPS) || (key >= 'A' && key <= 'Z'))
    {
        if (event.message == 0 && composition[0]) // MSG_CHAR
        {
            append(reply->text, composition);
            composition[0] = 0;
            page           = 0;
            char bytes[5]  = {};
            memcpy(bytes, &key, 4);
            append(reply->text, bytes);
            reply->action = XIME_REPLY_COMMIT_UTF8;
        }
    }
    else if (event.message == 10 || event.message == 9 || event.message == 16)
    {
        // Text is processed exactly once at MSG_CHAR/MSG_SPCHAR. Consume raw
        // keys while composing, so built-in input controls cannot insert them.
        if (composition[0] || (key >= 'a' && key <= 'z')) reply->action = XIME_REPLY_CONSUMED;
    }
    else if (event.message == 0 || event.message == 7)
    {
        if (key >= 'a' && key <= 'z')
        {
            size_t length = strlen(composition);
            if (length + 5 < sizeof(composition))
            {
                composition[length]     = (char)key;
                composition[length + 1] = 0;
            }
            page          = 0;
            reply->action = XIME_REPLY_CONSUMED;
        }
        else if (composition[0])
        {
            reply->action = XIME_REPLY_CONSUMED;
            if (key == '\b' || key == 129)
            {
                composition[strlen(composition) - 1] = 0;
                page                                 = 0;
            }
            else if (key == 128 || key == 27)
            {
                composition[0] = 0;
                page           = 0;
            }
            else if (key == '=' || key == 158)
                ++page;
            else if (key == '-' || key == 153)
            {
                if (page) --page;
            }
            else if (key == '\'')
            {
                size_t n = strlen(composition);
                if (composition[n - 1] != '\'' && n + 5 < sizeof(composition))
                {
                    composition[n]     = '\'';
                    composition[n + 1] = 0;
                }
            }
            else if (key == ' ' || (key >= '1' && key <= '9'))
            {
                uint32_t index = key == ' ' ? ui->selected : (uint32_t)(key - '1');
                if (index < ui->count)
                {
                    append(reply->text, ui->candidates[index]);
                    memmove(composition, composition + consumed, strlen(composition + consumed) + 1);
                    while (composition[0] == '\'')
                        memmove(composition, composition + 1, strlen(composition));
                    page          = 0;
                    reply->action = XIME_REPLY_COMMIT_UTF8;
                }
            }
            else if (key == '\n' || key == 131)
            {
                append(reply->text, composition);
                composition[0] = 0;
                page           = 0;
                reply->action  = XIME_REPLY_COMMIT_UTF8;
            }
            else if (key >= ' ' && key < 128)
            {
                append(reply->text, composition);
                composition[0] = 0;
                page           = 0;
                char text[2]   = {(char)key, 0};
                append(reply->text, text);
                reply->action = XIME_REPLY_COMMIT_UTF8;
            }
        }
    }
    if (event.message == 10 && key < 256) consumed_keys[key] = reply->action != XIME_REPLY_PASS;
    memset(ui->candidates, 0, sizeof(ui->candidates));
    candidates(ui);
}
