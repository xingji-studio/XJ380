#pragma once
#include "../xapi/include/xime.h"

struct PinyinEngine
{
    char    composition[XIME_TEXT_BYTES];
    XImeU32 mode, page, consumed;
    bool    suppress_space;
    bool    consumed_keys[256];
    PinyinEngine();
    void process(const XImeEvent &event, XImeReply *reply, XImeUi *ui, bool *mode_changed);
    void candidates(XImeUi *ui);
};
