#include "engine.h"
#include <errno.h>
#include <x3api.h>

int main(int argc, char **argv)
{
    XImeRegistration registration = {};
    registration.size             = sizeof(registration);
    registration.version          = XIME_ABI_VERSION;
    strcpy(registration.id, "xingji.pinyin");
    strcpy(registration.name, "星际拼音");
    int64_t registered = xapi_ImeRegister(&registration);
    if (registered < 0) return 1;
    // Running the application manually registers it. Only the manager's
    // controlled launch can attach to the keyboard stream.
    if (argc > 1 && !strcmp(argv[1], "--register")) return 0;
    XImeSession session = {};
    session.size        = sizeof(session);
    session.version     = XIME_ABI_VERSION;
    if (xapi_ImeAttach(&session) < 0) return 0;
    PinyinEngine engine;
    while (true)
    {
        XImeEvent event = {};
        event.size      = sizeof(event);
        event.version   = XIME_ABI_VERSION;
        int64_t result  = xapi_ImeGetEvent(&event);
        if (result == -EAGAIN)
        {
            xapi_Sleep(5);
            continue;
        }
        if (result < 0) break;
        XImeReply reply;
        XImeUi    ui;
        bool      mode_changed;
        uint32_t  old_mode = engine.mode;
        engine.process(event, &reply, &ui, &mode_changed);
        if (event.kind == XIME_EVENT_RESET) continue;
        if (mode_changed)
        {
            XImeMode mode = {};
            mode.size     = sizeof(mode);
            mode.version  = XIME_ABI_VERSION;
            mode.session  = session.session;
            mode.mode     = engine.mode;
            if (xapi_ImeSetMode(&mode) < 0) engine.mode = old_mode;
        }
        xapi_ImeUpdateUi(&ui);
        if (xapi_ImeReplyEvent(&reply) < 0)
        {
            engine.composition[0] = 0;
            engine.page           = 0;
        }
    }
    return 0;
}
