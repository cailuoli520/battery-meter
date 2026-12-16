#define _GNU_SOURCE
#include "meter.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <unistd.h>

static volatile sig_atomic_t stopping;
static long flushed, cpu_start;
static const struct sockaddr_un local = { .sun_family = AF_UNIX, .sun_path = PACKET_PATH };

static void stop(int sig) { (void)sig; stopping = 1; }

static void checkpoint(Meter *m) {
    long now = clock_ms(CLOCK_PROCESS_CPUTIME_ID);
    m->cpu_ms += now - cpu_start;
    cpu_start = now;
    save_meter(m);
    flushed = m->last.ms;
}

static void collect(Meter *m, Sample s, bool force) {
    Sample prev = m->last;
    read_sample(&s, &prev);
    bool changed = !prev.fields || s.status != prev.status;
    if ((prev.fields && changed) || !m->fcc) read_ratings(m);
    account(m, &s);
    if (changed || s.cap != prev.cap) log_change(m);
    low_snapshot(m, low(&prev));
    if (force || changed || s.ms - flushed >= SAVE_MS) checkpoint(m);
}

/* Reports use a private copy. Only the daemon ever updates a live session. */
static void preview(Meter *m) {
    Sample s = {0};
    read_sample(&s, NULL);
    long net = m->net, count = m->samples, prev_status = m->last.status;
    account(m, &s);
    if (!m->net && s.status == prev_status) m->net = net;
    m->samples = count;
}

static int listen_local(void) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    unlink(PACKET_PATH);
    if (bind(fd, (const struct sockaddr *)&local, sizeof(local)) == 0 && listen(fd, 4) == 0)
        return fd;
    close(fd);
    return -1;
}

static bool serve(int server, Meter *m) {
    int fd = accept4(server, NULL, NULL, SOCK_CLOEXEC);
    if (fd < 0) return false;
    char op;
    bool wrote = false;
    struct pollfd p = { .fd = fd, .events = POLLIN };
    if (poll(&p, 1, 200) > 0 && recv(fd, &op, 1, 0) == 1) {
        Meter reply;
        if (op == 'S') {
            collect(m, (Sample){0}, true);
            wrote = true;
            reply = *m;
        } else {
            reply = *m;
            preview(&reply);
            reply.cpu_ms += clock_ms(CLOCK_PROCESS_CPUTIME_ID) - cpu_start;
        }
        send(fd, &reply, sizeof(reply), MSG_NOSIGNAL | MSG_DONTWAIT);
    }
    close(fd);
    return wrote;
}

static bool request(Meter *m, bool once) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct pollfd p = { .fd = fd, .events = POLLIN };
    char op = once ? 'S' : 'R';
    bool ok = !connect(fd, (const struct sockaddr *)&local, sizeof(local)) &&
              send(fd, &op, 1, MSG_NOSIGNAL) == 1 && poll(&p, 1, 2000) > 0 &&
              recv(fd, m, sizeof(*m), 0) == (ssize_t)sizeof(*m);
    close(fd);
    return ok;
}

static long schedule_next(int *timer, const Sample *s) {
    long ms = s->ms + 1000L * sample_period(s);
    if (*timer >= 0) {
        struct itimerspec spec = { .it_value = { ms / 1000, ms % 1000 * 1000000 } };
        if (timerfd_settime(*timer, TFD_TIMER_ABSTIME, &spec, NULL) < 0) {
            close(*timer);
            *timer = -1;
        }
    }
    return ms;
}

static int run(Meter *m) {
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    signal(SIGHUP, SIG_IGN);
    int server = listen_local();
    /* Non-alarm BOOTTIME expires over suspend but never wakes a sleeping phone. */
    int timer = timerfd_create(CLOCK_BOOTTIME, TFD_NONBLOCK | TFD_CLOEXEC);
    struct pollfd p[] = { {battery_events(), POLLIN, 0}, {timer, POLLIN, 0}, {server, POLLIN, 0} };
    long due = schedule_next(&p[1].fd, &m->last);
    while (!stopping) {
        int timeout = -1;
        if (p[1].fd < 0) {
            long left = due - clock_ms(CLOCK_BOOTTIME);
            timeout = left > 0 ? (int)left : 0;
        }
        int n = poll(p, 3, timeout);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        Sample s = {0};
        bool event = (p[0].revents & POLLIN) && next_event(p[0].fd, &m->last, &s);
        if (p[0].revents & (POLLHUP | POLLNVAL)) {
            close(p[0].fd);
            p[0].fd = -1;
        }
        if (p[0].revents & POLLERR) {
            int error;
            socklen_t len = sizeof(error);
            getsockopt(p[0].fd, SOL_SOCKET, SO_ERROR, &error, &len);
        }
        if (p[1].revents & POLLIN) {
            uint64_t ticks;
            read(timer, &ticks, sizeof(ticks));
        }
        if (event || !n || (p[1].revents & POLLIN)) {
            collect(m, s, false);
            due = schedule_next(&p[1].fd, &m->last);
        }
        if ((p[2].revents & POLLIN) && serve(server, m)) due = schedule_next(&p[1].fd, &m->last);
    }
    checkpoint(m);
    if (server >= 0) unlink(PACKET_PATH);
    return 0;
}

static int enter_module(void) {
    char exe[PATH_MAX];
    ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe)-1);
    if (len <= 0) return -1;
    exe[len] = 0;
    char *bin = strrchr(exe, '/');
    if (!bin) return -1;
    *bin = 0;
    bin = strrchr(exe, '/');
    if (!bin) return -1;
    *bin = 0;
    return chdir(exe);
}

int main(int argc, char **argv) {
    umask(0077);
    if (enter_module()) return 1;
    setenv("TZ", "CST-8", 0);
    bool daemon = argc >= 2 && !strcmp(argv[1], "run");
    bool once = argc >= 2 && !strcmp(argv[1], "once");
    bool verbose = argc >= 3 && !strcmp(argv[2], "-v");
    Meter m = {0};
    if (!daemon) {
        if (request(&m, once)) {
            report(&m, verbose);
            return 0;
        }
        if (!once) {
            m = (Meter){0};
            load_meter(&m, false);
            preview(&m);
            report(&m, verbose);
            return 0;
        }
    }
    int lock = open("pid", O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) return daemon ? 0 : 1;
    ftruncate(lock, 0);
    if (daemon) dprintf(lock, "%ld\n", (long)getpid());
    m = (Meter){0};
    load_meter(&m, true);
    collect(&m, (Sample){0}, true);
    if (daemon) {
        run(&m);
        ftruncate(lock, 0);
    } else report(&m, verbose);
    close(lock);
    return 0;
}
