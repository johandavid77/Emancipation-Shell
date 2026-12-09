#define _GNU_SOURCE
#include "util/proc.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static double mono_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

bool proc_capture(const char *cmd, char *out, size_t out_sz, int timeout_ms)
{
    if (!cmd) return false;
    if (out && out_sz) out[0] = '\0';

    int pfd[2];
    if (pipe(pfd) < 0) return false;

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        close(pfd[0]);
        if (pfd[1] != STDOUT_FILENO) {
            dup2(pfd[1], STDOUT_FILENO);
            close(pfd[1]);
        }
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);

    size_t n = 0;
    bool timed_out = false;
    double deadline = mono_sec() + (timeout_ms > 0 ? timeout_ms : 0) / 1000.0;
    for (;;) {
        double left = deadline - mono_sec();
        if (timeout_ms > 0 && left <= 0) {
            timed_out = true;
            break;
        }
        struct pollfd p = { .fd = pfd[0], .events = POLLIN };
        int wait_ms = timeout_ms > 0 ? (int)(left * 1000.0) : -1;
        int r = poll(&p, 1, wait_ms);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) {
            timed_out = true;
            break;
        }
        char scratch[256];
        bool store = out && n < out_sz - 1;
        char *dst = store ? out + n : scratch;
        size_t cap = store ? out_sz - 1 - n : sizeof(scratch);
        ssize_t k = read(pfd[0], dst, cap);
        if (k <= 0) break;
        if (store) n += (size_t)k;
    }
    close(pfd[0]);
    if (timed_out) kill(pid, SIGKILL);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (out && out_sz) out[n] = '\0';
    return !timed_out && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
