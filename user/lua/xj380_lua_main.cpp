#include "xj380_lua_compat.h"

extern "C" {
#define main xj380_lua_c_main
#include "../../third_party/lua-5.5.0/src/lua.c"
#undef main
}

int xj380_lua_cpp_main(int argc, char *argv[], char *envp[]) asm("_Z4mainiPPcS0_");

int xj380_lua_cpp_main(int argc, char *argv[], char *envp[])
{
    (void)envp;
    return xj380_lua_c_main(argc, argv);
}
