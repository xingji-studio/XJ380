#include "include/xi18n.h"
#include "include/libsys.h"
#include "../../include/user/language.h"

extern "C" int xapi_GetLanguage(void)
{
    INT64 result = (INT64)enter_syscall(XJ380_GET_UI_LANGUAGE_SYSCALL, 0, 0, 0, 0, 0, 0);
    return result >= 0 && result < XJ380_LANGUAGE_COUNT ? (int)result : XJ380_LANGUAGE_ZH_CN;
}
