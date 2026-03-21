#include "x3api.h"

static int print_line(const char *text)
{
    xapi_OutputSerial((WSTR)text);
    return 0;
}

static void print_ipc_event(const XIpcEvent *event)
{
    char buffer[96];
    memset(buffer, 0, sizeof(buffer));
    sprintf(buffer, "ipcpipe: ipc event pid=%d type=%d\n", event->pid, event->type);
    print_line(buffer);
}

int main(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    int pipefd[2] = {-1, -1};
    if (pipe(pipefd) != 0)
    {
        print_line("ipcpipe: pipe failed\n");
        return 1;
    }

    int ipcfd = xapi_GetIpcFd();
    if (ipcfd < 0)
    {
        print_line("ipcpipe: get ipc fd failed\n");
        close(pipefd[0]);
        close(pipefd[1]);
        return 1;
    }

    uint64_t pid = fork();
    if ((int64_t)pid < 0)
    {
        print_line("ipcpipe: fork failed\n");
        close(ipcfd);
        close(pipefd[0]);
        close(pipefd[1]);
        return 1;
    }

    if (pid == 0)
    {
        const char msg[] = "child->parent pipe message";
        close(pipefd[0]);

        int written = write(pipefd[1], (char *)msg, sizeof(msg) - 1);
        if (written != (int)(sizeof(msg) - 1))
        {
            print_line("ipcpipe: child write failed\n");
            close(pipefd[1]);
            return 2;
        }

        print_line("ipcpipe: child write ok\n");
        close(pipefd[1]);
        return 0;
    }

    close(pipefd[1]);

    char buffer[128];
    memset(buffer, 0, sizeof(buffer));

    struct pollfd fds[2];
    memset(fds, 0, sizeof(fds));
    fds[0].fd = pipefd[0];
    fds[0].events = POLLIN;
    fds[1].fd = ipcfd;
    fds[1].events = POLLIN;

    int ready = poll(fds, 2, 5000);
    if (ready <= 0)
    {
        print_line("ipcpipe: poll timeout or error\n");
        close(ipcfd);
        close(pipefd[0]);
        return 3;
    }

    int received = -1;
    if (fds[0].revents & POLLIN)
    {
        received = read(pipefd[0], buffer, sizeof(buffer) - 1);
    }
    if (received < 0)
    {
        print_line("ipcpipe: parent read failed\n");
        close(ipcfd);
        close(pipefd[0]);
        return 3;
    }

    print_line("ipcpipe: parent received: ");
    write(1, buffer, (uint64_t)received);
    print_line("\n");

    if (fds[1].revents & POLLIN)
    {
        XIpcEvent event;
        memset(&event, 0, sizeof(event));
        int ipc_received = read(ipcfd, (char *)&event, sizeof(event));
        if (ipc_received == (int)sizeof(event))
        {
            print_ipc_event(&event);
        }
    }

    received = read(pipefd[0], buffer, sizeof(buffer) - 1);
    if (received == 0)
    {
        print_line("ipcpipe: eof ok\n");
    }
    else
    {
        print_line("ipcpipe: eof check failed\n");
    }

    close(ipcfd);
    close(pipefd[0]);
    return 0;
}
