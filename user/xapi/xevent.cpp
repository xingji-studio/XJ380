#include "./include/xevent.h"

bool xapi_EventLoopInit(XEventLoop *loop)
{
    if (loop == NULL) return false;

    loop->message_fd = xapi_GetMessageFd();
    loop->ipc_fd = xapi_GetIpcFd();
    return loop->message_fd >= 0 && loop->ipc_fd >= 0;
}

void xapi_EventLoopClose(XEventLoop *loop)
{
    if (loop == NULL) return;

    if (loop->message_fd >= 0)
    {
        close(loop->message_fd);
        loop->message_fd = -1;
    }

    if (loop->ipc_fd >= 0)
    {
        close(loop->ipc_fd);
        loop->ipc_fd = -1;
    }
}

int xapi_EventLoopWait(XEventLoop *loop, const struct pollfd *extra_fds, UINT64 extra_count, int timeout, XEvent *event)
{
    if (loop == NULL || event == NULL) return -1;

    UINT64 base_count = 2;
    UINT64 poll_count = base_count + extra_count;
    struct pollfd *pollfds = (struct pollfd *)malloc(sizeof(struct pollfd) * poll_count);
    if (pollfds == NULL) return -1;

    memset(pollfds, 0, sizeof(struct pollfd) * poll_count);
    memset(event, 0, sizeof(*event));

    pollfds[0].fd = loop->message_fd;
    pollfds[0].events = POLLIN;
    pollfds[1].fd = loop->ipc_fd;
    pollfds[1].events = POLLIN;

    for (UINT64 i = 0; i < extra_count; ++i)
    {
        pollfds[base_count + i] = extra_fds[i];
    }

    int ready = poll(pollfds, poll_count, timeout);
    if (ready <= 0)
    {
        free(pollfds);
        return ready;
    }

    if (pollfds[0].revents & POLLIN)
    {
        XGuiEvent gui;
        memset(&gui, 0, sizeof(gui));
        if (read(loop->message_fd, (char *)&gui, sizeof(gui)) == (int)sizeof(gui))
        {
            event->kind = XEVENT_GUI;
            event->fd = loop->message_fd;
            event->revents = pollfds[0].revents;
            event->gui = gui;
            free(pollfds);
            return 1;
        }
    }

    if (pollfds[1].revents & POLLIN)
    {
        XIpcEvent ipc;
        memset(&ipc, 0, sizeof(ipc));
        if (read(loop->ipc_fd, (char *)&ipc, sizeof(ipc)) == (int)sizeof(ipc))
        {
            event->kind = XEVENT_IPC;
            event->fd = loop->ipc_fd;
            event->revents = pollfds[1].revents;
            event->ipc = ipc;
            free(pollfds);
            return 1;
        }
    }

    for (UINT64 i = 0; i < extra_count; ++i)
    {
        if (pollfds[base_count + i].revents == 0) continue;
        event->kind = XEVENT_FD;
        event->fd = pollfds[base_count + i].fd;
        event->revents = pollfds[base_count + i].revents;
        free(pollfds);
        return 1;
    }

    free(pollfds);
    return 0;
}
