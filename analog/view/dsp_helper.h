/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ANALOG_DSP_HELPER_H
#define ANALOG_DSP_HELPER_H
/* The viewer's end of view/analog_dsp.c, which starts both XC4500 and undoes it when the socket closes. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct { pid_t pid; int fd; } dsp_helper_t;

/* The next answer, or 0. */
static inline char dsp_helper_answer(const dsp_helper_t *h, int ms)
{
    struct pollfd p = {.fd = h->fd, .events = POLLIN};
    char c = 0;
    int n;
    do
        n = poll(&p, 1, ms);
    while (n < 0 && errno == EINTR);
    return n > 0 && read(h->fd, &c, 1) == 1 ? c : 0;
}

/* Close the socket and wait until everything is undone. Returns 0 if it does not end. */
static inline int dsp_helper_stop(dsp_helper_t *h)
{
    int n;
    close(h->fd);
    for (n = 0; n < 800; n++) {
        pid_t r = waitpid(h->pid, NULL, WNOHANG);
        if (r == h->pid || (r < 0 && errno == ECHILD))
            return 1;
        usleep(10000);
    }
    return 0;
}

/* Returns 1 when all is loaded: the next tuning starts the drawing. 0: nothing is left changed. */
static inline int dsp_helper_start(dsp_helper_t *h, const char *program, const char *image, const char *log)
{
    int s[2], i;
    if (access(program, X_OK) != 0 || access(image, R_OK) != 0 || socketpair(AF_UNIX, SOCK_STREAM, 0, s) != 0)
        return 0;
    fcntl(s[0], F_SETFD, FD_CLOEXEC); /* or analog_tune would keep it open */
    h->fd = s[0];
    h->pid = fork();
    if (h->pid == 0) {
        /* Only what may be called after fork() in a process with threads. DJI's files must not stay open here. */
        dup2(s[1], 3);
        int out = open(log, O_WRONLY | O_APPEND | O_CREAT, 0600);
        dup2(out, 1);
        dup2(out, 2);
        for (i = 4; i < 1024; i++)
            close(i);
        execl(program, program, image, "3", (char *)NULL);
        _exit(127);
    }
    close(s[1]);
    if (h->pid > 0 && dsp_helper_answer(h, 5000) == 'R')
        return 1;
    if (h->pid > 0)
        dsp_helper_stop(h);
    else
        close(s[0]);
    return 0;
}

/* The viewer reads now. The answer says whether core #0 runs, but its records say it sooner. */
static inline void dsp_helper_go(const dsp_helper_t *h)
{
    (void)!write(h->fd, "G", 1);
}
#endif
