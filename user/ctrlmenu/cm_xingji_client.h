#pragma once

#include <stdint.h>
#include "cm_xingji_avatar.h"

// Only presentation data crosses into the UI. Neither the device code nor
// the OAuth token pair belongs in controls, clipboard contents or settings.
struct XingjiView
{
    const char *status;
    char        username[512], subject[32], code[16];
    uint64_t    registered_at;
    unsigned    seconds;
    bool        busy, authorizing, connected, can_refresh, can_clear, throttled;
};

const XingjiView   &xingji_view();
const XingjiAvatar *xingji_avatar();
const char         *xingji_verification_url();
void                xingji_init();
void                xingji_login();
void                xingji_cancel();
void                xingji_refresh();
void                xingji_logout();
void                xingji_close();
bool                xingji_tick(uint64_t now, bool visible);
