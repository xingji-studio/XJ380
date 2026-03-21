#pragma once

#include "xguiapi.h"
#include "xposix/stdio.h"
#include "xposix/unistd.h"

typedef struct XEventLoop
{
    int message_fd;
    int ipc_fd;
} XEventLoop;

typedef enum XEventKind
{
    XEVENT_NONE = 0,
    XEVENT_GUI = 1,
    XEVENT_IPC = 2,
    XEVENT_FD = 3,
} XEventKind;

typedef struct XEvent
{
    XEventKind kind;
    int fd;
    short revents;
    XGuiEvent gui;
    XIpcEvent ipc;
} XEvent;

bool xapi_EventLoopInit(XEventLoop *loop);
void xapi_EventLoopClose(XEventLoop *loop);
int xapi_EventLoopWait(XEventLoop *loop, const struct pollfd *extra_fds, UINT64 extra_count, int timeout, XEvent *event);
