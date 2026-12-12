/* SPDX-License-Identifier: LGPL-2.1-or-later */

#include <fcntl.h>
#include <linux/sockios.h>
#include <signal.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sd-event.h"

#include "alloc-util.h"
#include "fd-util.h"
#include "journald-manager.h"
#include "journald-stream.h"
#include "log.h"
#include "socket-util.h"
#include "string-util.h"
#include "tests.h"

/* A journald on one end of a stream (fd, which it takes), as one that got the stream back from the
 * service manager's fd store: past the stream's header, its lines forwarded to kmsg, here kmsg_fd. */
static Manager *journald_on(int fd, int kmsg_fd, StdoutStream **ret) {
        Manager *m = NULL;
        StdoutStream *s;

        ASSERT_OK(manager_new(&m));
        manager_merge_configs(m);
        m->config.storage = STORAGE_NONE;
        m->config.max_level_kmsg = LOG_DEBUG;
        m->dev_kmsg_fd = kmsg_fd;
        ASSERT_OK(sd_event_default(&m->event));

        ASSERT_OK(stdout_stream_install(m, fd, &s));
        s->state = STDOUT_STREAM_RUNNING;
        s->priority = LOG_INFO;
        s->forward_to_kmsg = true;
        ASSERT_NOT_NULL(s->identifier = strdup("t"));

        if (ret)
                *ret = s;
        return m;
}

/* What the kmsg pipe has, appended to *buf (nonblocking). */
static void read_kmsg(int fd, char **buf, size_t *n) {
        for (;;) {
                char chunk[65536];
                ssize_t k = read(fd, chunk, sizeof(chunk));
                if (k < 0 && errno == EAGAIN)
                        return;
                ASSERT_OK_ERRNO(k);
                if (k == 0)
                        return;
                ASSERT_NOT_NULL(*buf = realloc(*buf, *n + k + 1));
                memcpy(*buf + *n, chunk, k);
                *n += k;
                (*buf)[*n] = 0;
        }
}

static int siocinq(int fd) {
        int v;

        ASSERT_OK_ERRNO(ioctl(fd, SIOCINQ, &v));
        return v;
}

/* journald killed (SIGKILL) again and again while it works through a stream's lines, each time started
 * again on the same socket, which the service manager keeps (its fd store): no line is lost. One may be
 * forwarded twice (killed after it was dispatched, before it was taken off the socket), never skipped. */
#define N_LINES 30000U
#define KILL_EVERY 3000U

TEST(stream_kill_loses_no_line) {
        _cleanup_close_pair_ int stream[2] = EBADF_PAIR, kmsg[2] = EBADF_PAIR;
        _cleanup_free_ char *out = NULL;
        size_t n = 0;
        unsigned kills = 0, dups = 0, max = 0;
        pid_t pid = 0;

        ASSERT_OK_ERRNO(socketpair(AF_UNIX, SOCK_STREAM|SOCK_CLOEXEC, 0, stream));
        ASSERT_OK(setsockopt_int(stream[0], SOL_SOCKET, SO_PASSCRED, true));
        ASSERT_OK_ERRNO(pipe2(kmsg, O_CLOEXEC|O_NONBLOCK));

        for (unsigned i = 1; i <= N_LINES; i++) {
                if (i % KILL_EVERY == 1) {
                        if (pid > 0) {
                                ASSERT_OK_ERRNO(kill(pid, SIGKILL));
                                ASSERT_OK_ERRNO(waitpid(pid, NULL, 0));
                                kills++;
                        }
                        pid = fork();
                        ASSERT_OK_ERRNO(pid);
                        if (pid == 0) {
                                _cleanup_(manager_freep) Manager *m = NULL;

                                m = journald_on(fd_move_above_stdio(ASSERT_OK_ERRNO(dup(stream[0]))),
                                                ASSERT_OK_ERRNO(dup(kmsg[1])), NULL);
                                (void) sd_event_loop(m->event);
                                _exit(EXIT_FAILURE);
                        }
                }

                char line[32];
                xsprintf(line, "line %u\n", i);
                ASSERT_EQ(write(stream[1], line, strlen(line)), (ssize_t) strlen(line));
                read_kmsg(kmsg[0], &out, &n);
        }
        ASSERT_OK_ERRNO(kill(pid, SIGKILL));
        ASSERT_OK_ERRNO(waitpid(pid, NULL, 0));
        kills++;

        /* The last journald, here: what is left in the socket. */
        {
                _cleanup_(manager_freep) Manager *m =
                        journald_on(ASSERT_OK_ERRNO(dup(stream[0])), ASSERT_OK_ERRNO(dup(kmsg[1])), NULL);
                while (siocinq(stream[0]) > 0)
                        ASSERT_OK(sd_event_run(m->event, UINT64_MAX));
        }
        read_kmsg(kmsg[0], &out, &n);

        /* Every line, in order, each at most one after the highest before it. */
        for (const char *p = out; p && (p = strstr(p, "]: line ")); p++) {
                unsigned k;

                ASSERT_EQ(sscanf(p, "]: line %u", &k), 1);
                if (k > max + 1)
                        log_error("line %u lost: the next after %u is %u", max + 1, max, k);
                ASSERT_LE(k, max + 1);
                if (k <= max)
                        dups++;
                max = MAX(max, k);
        }
        ASSERT_EQ(max, N_LINES);
        log_info("%u lines, journald killed %u times: none lost, %u forwarded twice", N_LINES, kills, dups);
}

/* A partial line at the end of what was read stays in the socket while complete lines come before it,
 * and is read again with the rest; alone (no complete line read) it moves into the buffer, so that the
 * socket does not stay readable; and where another writer's data starts (a read never joins two
 * writers), the line so far is flushed. */
TEST(stream_partial_lines) {
        _cleanup_close_pair_ int stream[2] = EBADF_PAIR, kmsg[2] = EBADF_PAIR;
        _cleanup_(manager_freep) Manager *m = NULL;
        _cleanup_free_ char *out = NULL;
        StdoutStream *s;
        size_t n = 0;

        ASSERT_OK_ERRNO(socketpair(AF_UNIX, SOCK_STREAM|SOCK_CLOEXEC, 0, stream));
        ASSERT_OK(setsockopt_int(stream[0], SOL_SOCKET, SO_PASSCRED, true));
        ASSERT_OK_ERRNO(pipe2(kmsg, O_CLOEXEC|O_NONBLOCK));
        m = journald_on(ASSERT_OK_ERRNO(dup(stream[0])), TAKE_FD(kmsg[1]), &s);

        /* A complete line and a partial one: the line forwarded, the partial one left in the socket. */
        ASSERT_EQ(write(stream[1], "one\nab", 6), 6);
        ASSERT_OK(sd_event_run(m->event, UINT64_MAX));
        ASSERT_EQ(siocinq(stream[0]), 2);
        ASSERT_EQ(s->length, 0U);

        /* Read again alone: into the buffer, the socket empty, nothing more to do. */
        ASSERT_OK(sd_event_run(m->event, UINT64_MAX));
        ASSERT_EQ(siocinq(stream[0]), 0);
        ASSERT_EQ(s->length, 2U);
        ASSERT_EQ(sd_event_run(m->event, 0), 0);

        /* Its end: the line whole. */
        ASSERT_EQ(write(stream[1], "c\n", 2), 2);
        ASSERT_OK(sd_event_run(m->event, UINT64_MAX));
        ASSERT_EQ(siocinq(stream[0]), 0);
        ASSERT_EQ(s->length, 0U);

        /* A partial line, then another process's: the first flushed when the second's data comes. */
        ASSERT_EQ(write(stream[1], "xy", 2), 2);
        ASSERT_OK(sd_event_run(m->event, UINT64_MAX));
        ASSERT_EQ(s->length, 2U);
        pid_t pid = ASSERT_OK_ERRNO(fork());
        if (pid == 0) {
                if (write(stream[1], "two\n", 4) != 4)
                        _exit(EXIT_FAILURE);
                _exit(EXIT_SUCCESS);
        }
        ASSERT_OK_ERRNO(waitpid(pid, NULL, 0));
        while (siocinq(stream[0]) > 0)
                ASSERT_OK(sd_event_run(m->event, UINT64_MAX));

        read_kmsg(kmsg[0], &out, &n);
        log_info("forwarded:\n%s", out);
        ASSERT_NOT_NULL(strstr(out, "]: one\n"));
        ASSERT_NOT_NULL(strstr(out, "]: abc\n"));
        ASSERT_NOT_NULL(strstr(out, "]: xy\n"));
        ASSERT_NOT_NULL(strstr(out, "]: two\n"));
        ASSERT_TRUE(strstr(out, "]: xy\n") < strstr(out, "]: two\n"));
}

DEFINE_TEST_MAIN(LOG_INFO);
