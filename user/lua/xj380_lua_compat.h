#pragma once

#define LUA_USE_C89
#define LUA_PROGNAME "lua"
#define LUA_PATH_DEFAULT "/system/lua/?.lua;/system/lua/?/init.lua;./?.lua;./?/init.lua"
#define LUA_CPATH_DEFAULT ""

#define lua_getlocaledecpoint() '.'
#define lua_stdin_is_tty() 1
#define lua_writestring(s, l) fwrite((s), sizeof(char), (l), stdout)
#define lua_writeline() (lua_writestring("\n", 1), fflush(stdout))
#define lua_writestringerror(s, p) (fprintf(stderr, (s), (p)), fflush(stderr))

#include "xposix.h"
