#include "x3api.h"

static void print_line(const char *text)
{
    xapi_OutputSerial((char *)text);
}

static int run_child_writer(int write_fd)
{
    xapi_Sleep(200);
    const char msg[] = "pselect child message";
    write(write_fd, (char *)msg, sizeof(msg) - 1);
    close(write_fd);
    return 0;
}

int main(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    int ipcfd = xapi_GetIpcFd();
    int pipefd[2] = {-1, -1};
    if (ipcfd < 0 || pipe(pipefd) != 0)
    {
        print_line("pselect_ipc: setup failed\n");
        return 1;
    }

    uint64_t pid = fork();
    if ((int64_t)pid < 0)
    {
        print_line("pselect_ipc: fork failed\n");
        return 2;
    }

    if (pid == 0)
    {
        close(pipefd[0]);
        return run_child_writer(pipefd[1]);
    }

    close(pipefd[1]);

    bool got_pipe = false;
    bool got_ipc = false;
    char pipe_buf[64];
    memset(pipe_buf, 0, sizeof(pipe_buf));

    for (int round = 0; round < 4 && !(got_pipe && got_ipc); ++round)
    {
        fd_set readfds;
        FD_ZERO(&readfds);
        if (pipefd[0] >= 0) FD_SET(pipefd[0], &readfds);
        if (ipcfd >= 0) FD_SET(ipcfd, &readfds);

        struct timespec timeout;
        timeout.tv_sec = 5;
        timeout.tv_nsec = 0;

        int maxfd = ipcfd;
        if (pipefd[0] > maxfd) maxfd = pipefd[0];
        int nfds = maxfd + 1;
        int ready = pselect6(nfds, &readfds, NULL, NULL, &timeout, NULL);
        if (ready <= 0)
        {
            print_line("pselect_ipc: pselect timeout or error\n");
            break;
        }

        if (pipefd[0] >= 0 && FD_ISSET(pipefd[0], &readfds) && !got_pipe)
        {
            int n = read(pipefd[0], pipe_buf, sizeof(pipe_buf) - 1);
            if (n > 0)
            {
                got_pipe = true;
                close(pipefd[0]);
                pipefd[0] = -1;
            }
        }

        if (ipcfd >= 0 && FD_ISSET(ipcfd, &readfds) && !got_ipc)
        {
            XIpcEvent event;
            memset(&event, 0, sizeof(event));
            if (read(ipcfd, (char *)&event, sizeof(event)) == (int)sizeof(event))
            {
                if (event.type == 5 && event.pid == (int)pid) got_ipc = true;
            }
        }
    }

    if (pipefd[0] >= 0) close(pipefd[0]);
    close(ipcfd);

    if (!got_pipe || !got_ipc)
    {
        print_line("pselect_ipc: failed\n");
        return 3;
    }

    print_line("pselect_ipc: ok\n");
    return 0;
}
