/* Product terminal/user XAPI must stay outside provider CLEAR_RUN. */
#include <graphics/GOP.hpp>
#include <graphics/sheet.h>
#include <graphics/window/window.h>
#include <ps2/mouse.h>
#define OPENXJ380_XTUI_NO_GUI
#include "../kernel/syscall/xapi/xtui.cpp"
