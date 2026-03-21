#include "x3api.h"

static HDLE window_handle = 0;
static XCanvas window_canvas;
static XCOLORA window_pixels[720 * 420];
static bool running = true;
static int log_count = 0;
static char log_lines[14][96];
static const UINT64 kQuitButtonId = 1;
static const int kQuitButtonX1 = 600;
static const int kQuitButtonY1 = 56;
static const int kQuitButtonX2 = 690;
static const int kQuitButtonY2 = 84;

static void push_line(const char *text)
{
    if (text == NULL) return;

    if (log_count < 14)
    {
        strcpy(log_lines[log_count], text);
        log_count++;
        return;
    }

    for (int i = 1; i < 14; ++i)
    {
        strcpy(log_lines[i - 1], log_lines[i]);
    }
    strcpy(log_lines[13], text);
}

static void draw_ui()
{
    xapi_CanvasClear(&window_canvas, 0xF3F0EAFF);
    xapi_CanvasFillRect(&window_canvas, 0, 0, 719, 47, 0x204B57FF);
    xapi_CanvasFillRect(&window_canvas, 16, 108, 703, 392, 0xFFFDF8FF);
    xapi_CanvasStrokeRect(&window_canvas, 16, 108, 703, 392, 0xB8ADA1FF);
    xapi_CanvasFillRect(&window_canvas, kQuitButtonX1, kQuitButtonY1, kQuitButtonX2, kQuitButtonY2, 0xD96C3AFF);
    xapi_CanvasStrokeRect(&window_canvas, kQuitButtonX1, kQuitButtonY1, kQuitButtonX2, kQuitButtonY2, 0x9D431CFF);
    xapi_CanvasDrawText(&window_canvas, 18, 10, "Poll GUI Demo", 0xFFFFFFFF);
    xapi_CanvasDrawText(&window_canvas, 18, 56, "No MsgProc thread. Events come from message_fd / ipc_fd / pipefd.",
                        0x1E2A2FFF);
    xapi_CanvasDrawText(&window_canvas, 18, 76, "Left click, type keys, or press q / right click to quit.",
                        0x1E2A2FFF);
    xapi_CanvasDrawText(&window_canvas, kQuitButtonX1 + 20, kQuitButtonY1 + 7, "Quit", 0xFFFFFFFF);

    for (int i = 0; i < log_count; ++i)
    {
        xapi_CanvasDrawText(&window_canvas, 28, 122 + i * 18, log_lines[i], 0x202020FF);
    }

    xapi_CanvasPresent(&window_canvas);
}

static void log_message_event(const XGuiEvent *event)
{
    char line[96];
    memset(line, 0, sizeof(line));

    switch (event->Type)
    {
    case MSG_CHAR:
        snprintf(line, sizeof(line), "message_fd: MSG_CHAR '%c' (%llu)", (char)event->lData, event->lData);
        if ((char)event->lData == 'q' || (char)event->lData == 'Q') running = false;
        break;
    case MSG_SPCHAR:
        snprintf(line, sizeof(line), "message_fd: MSG_SPCHAR 0x%llx", event->lData);
        break;
    case MSG_LBUTTON:
        snprintf(line, sizeof(line), "message_fd: MSG_LBUTTON x=%llu y=%llu", event->hData, event->lData);
        break;
    case MSG_RBUTTON:
        snprintf(line, sizeof(line), "message_fd: MSG_RBUTTON x=%llu y=%llu", event->hData, event->lData);
        running = false;
        break;
    case MSG_MOVE:
        snprintf(line, sizeof(line), "message_fd: MSG_MOVE x=%llu y=%llu", event->hData, event->lData);
        break;
    case MSG_CRL:
        snprintf(line, sizeof(line), "message_fd: MSG_CRL id=%llu data=%llu", event->hData, event->lData);
        if (event->hData == kQuitButtonId) running = false;
        break;
    default:
        snprintf(line, sizeof(line), "message_fd: type=%llu h=%llu l=%llu", event->Type, event->hData, event->lData);
        break;
    }

    push_line(line);
}

static void log_ipc_event(const XIpcEvent *event)
{
    char line[96];
    memset(line, 0, sizeof(line));
    snprintf(line, sizeof(line), "ipc_fd: pid=%d type=%u data0=%u", event->pid, event->type, event->data[0]);
    push_line(line);
}

int main(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    XEventLoop event_loop;
    memset(&event_loop, 0, sizeof(event_loop));
    event_loop.message_fd = -1;
    event_loop.ipc_fd = -1;

    int pipefd[2] = {-1, -1};
    bool pipe_message_sent = false;
    int pipe_wait_ticks = 0;
    if (pipe(pipefd) != 0)
    {
        xapi_OutputSerial((char *)"guipoll: pipe failed\n");
        return 1;
    }

    XWINDOW window;
    memset(&window, 0, sizeof(window));
    window.title = (char *)"Poll GUI Demo";
    window.width = 720;
    window.height = 420;
    window.sets = XWIN_NORMAL;
    xapi_CreateWindow(&window_handle, &window);
    xapi_Button(window_handle, kQuitButtonId, kQuitButtonX1, kQuitButtonY1, (char *)"Quit");
    memset(&window_canvas, 0, sizeof(window_canvas));
    window_canvas.handle = window_handle;
    window_canvas.width = 720;
    window_canvas.height = 420;
    window_canvas.pixels = window_pixels;
    xapi_CanvasClear(&window_canvas, 0x000000FF);

    if (!xapi_EventLoopInit(&event_loop))
    {
        xapi_OutputSerial((char *)"guipoll: event fd init failed\n");
        close(pipefd[0]);
        if (pipefd[1] >= 0) close(pipefd[1]);
        xapi_EventLoopClose(&event_loop);
        return 1;
    }

    xapi_OutputSerial((char *)"guipoll: ready\n");
    push_line("ready: waiting on message_fd, ipc_fd, and pipefd");
    draw_ui();

    while (running)
    {
        struct pollfd extra_fd;
        memset(&extra_fd, 0, sizeof(extra_fd));
        extra_fd.fd = pipefd[0];
        extra_fd.events = POLLIN;

        XEvent event;
        memset(&event, 0, sizeof(event));
        int ready = xapi_EventLoopWait(&event_loop, &extra_fd, 1, pipe_message_sent ? -1 : 100, &event);
        if (ready < 0) continue;

        if (ready == 0)
        {
            if (!pipe_message_sent)
            {
                pipe_wait_ticks++;
                if (pipe_wait_ticks >= 8)
                {
                    const char *msg = "pipe local says hello";
                    if (write(pipefd[1], (char *)msg, strlen(msg)) > 0)
                    {
                        push_line("pipefd: queued local demo message");
                    }
                    close(pipefd[1]);
                    pipefd[1] = -1;
                    pipe_message_sent = true;
                }
            }
            continue;
        }

        if (event.kind == XEVENT_GUI)
        {
            log_message_event(&event.gui);
        }
        else if (event.kind == XEVENT_IPC)
        {
            log_ipc_event(&event.ipc);
        }
        else if (event.kind == XEVENT_FD && event.fd == pipefd[0] && (event.revents & (POLLIN | POLLHUP)))
        {
            char buffer[64];
            memset(buffer, 0, sizeof(buffer));
            int n = read(pipefd[0], buffer, sizeof(buffer) - 1);
            if (n > 0)
            {
                char line[96];
                memset(line, 0, sizeof(line));
                snprintf(line, sizeof(line), "pipefd: %s", buffer);
                push_line(line);
            }
            else if (n == 0)
            {
                push_line("pipefd: EOF");
                close(pipefd[0]);
                pipefd[0] = -1;
            }
        }

        draw_ui();
    }

    xapi_EventLoopClose(&event_loop);
    if (pipefd[0] >= 0) close(pipefd[0]);
    if (pipefd[1] >= 0) close(pipefd[1]);
    xapi_CloseWindow(window_handle);
    xapi_OutputSerial((char *)"guipoll: exit\n");
    return 0;
}
